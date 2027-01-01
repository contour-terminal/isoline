// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/api/testing/DebuggedComponent.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/runtime/Store.hpp>

// isoline::debug on a component store: isoline::debug's own tests cover a core module's;
// wasi/ComponentDebug_test.cpp has a program of the wasi-sdk.

namespace isoline::component::api
{

namespace
{
    using debug::Resume;
    using debug::ResumeKind;
    using testing::DebuggedComponent;
    using Events = std::vector<std::string>;

    /// A guest of one core module, its exports `async` in type and lifted without `async`, so each runs on a
    /// fiber of its own thread and may wait. `callee` adds one.
    /// - `steps` calls it twice.
    /// - `traps` runs into an unreachable, and `drops` drops a handle it does not have.
    /// - `yields` calls it, yields and calls it again; `sleeps` calls it and suspends for good.
    /// - `threads` starts a thread that runs `worker`, calls callee, yields, and calls it again. `worker`
    ///   calls callee, yields three times, and calls it again: the first time in the turn after `threads`
    ///   yielded.
    /// - `crowd` starts two such threads and yields.
    /// - `traps-beside` starts one, yields, and runs into an unreachable.
    /// - `spins` never ends. `spins-beside` starts a thread that never ends and suspends, `trapped-beside`
    ///   one that runs into an unreachable; `brief-beside` starts one that calls callee, and yields to it.
    /// - `lends` starts a thread that calls callee 2,000 times, for a later turn, and calls it itself.
    /// - `parks` makes a thread and leaves it suspended, and calls callee. `switches`, for a handler,
    /// suspends
    ///   and resumes that thread instead.
    /// - `plain` is `steps`, not `async`: a call of it may not wait, but has a thread of its own as well, as
    ///   the instance has functions that may.
    /// - `called-back` calls callee and yields by its return, and does the same in the callback, which ends
    /// it.
    ///
    /// A second component instance has functions the first calls on the same stack: `posted`, whose
    /// post-return the same host function calls after it, and `bad`, which runs into an unreachable.
    /// `posts-beside` and `bad-beside` call them with a `worker` started and waiting. A third one may yield,
    /// so its functions run on threads of their own: `turns`, which does, `stuck`, which suspends for good,
    /// `bad-apart`, which `calls-apart` calls and which runs into an unreachable, and `late`, which yields
    /// first. `calls-others` calls callee, `posted` and `turns`.
    constexpr auto Guest = std::string_view { R"((component
      (component $other
        (core module $n
          (func $posted (export "posted") (result i32) (i32.add (i32.const 3) (i32.const 4)))
          (func $post-return (export "post-return") (param i32))
          (func $bad (export "bad") (result i32) (unreachable)))
        (core instance $i (instantiate $n))
        (func (export "posted") (result u32)
          (canon lift (core func $i "posted") (post-return (core func $i "post-return"))))
        (func (export "bad") (result u32) (canon lift (core func $i "bad"))))
      (component $threaded
        (core func $yield (canon thread.yield))
        (core func $suspend (canon thread.suspend))
        (core module $n
          (import "" "yield" (func $yield (result i32)))
          (import "" "suspend" (func $suspend (result i32)))
          (func $loops (export "loops") (result i32) (loop $again (br $again)) (unreachable))
          (func $stuck (export "stuck") (result i32) (call $suspend))
          (func $bad-apart (export "bad-apart") (result i32) (unreachable))
          (func $late (export "late") (result i32) (drop (call $yield)) (unreachable))
          (func $turns (export "turns") (result i32) (drop (call $yield)) (i32.const 9)))
        (core instance $i (instantiate $n (with "" (instance
          (export "yield" (func $yield)) (export "suspend" (func $suspend))))))
        (func (export "stuck") (result u32) (canon lift (core func $i "stuck")))
        (func (export "loops") (result u32) (canon lift (core func $i "loops")))
        (func (export "bad-apart") (result u32) (canon lift (core func $i "bad-apart")))
        (func (export "late") (result u32) (canon lift (core func $i "late")))
        (func (export "turns") (result u32) (canon lift (core func $i "turns"))))
      (instance $o (instantiate $other))
      (instance $p (instantiate $threaded))
      (core func $posted (canon lower (func $o "posted")))
      (core func $bad (canon lower (func $o "bad")))
      (core func $turns (canon lower (func $p "turns")))
      (core func $bad-apart (canon lower (func $p "bad-apart")))
      (core func $stuck (canon lower (func $p "stuck")))
      (core func $loops (canon lower (func $p "loops")))
      (core func $late (canon lower (func $p "late")))
      (core type $start (func (param i32)))
      (core module $libc (table (export "t") 5 funcref))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $suspend (canon thread.suspend))
      (core func $yield (canon thread.yield))
      (core func $then-resume (canon thread.suspend-then-resume))
      (type $r (resource (rep i32)))
      (core func $drop (canon resource.drop $r))
      (core func $return (canon task.return (result u32)))
      (core module $m
        (import "" "t" (table 5 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "suspend" (func $suspend (result i32)))
        (import "" "yield" (func $yield (result i32)))
        (import "" "drop" (func $drop (param i32)))
        (import "" "posted" (func $posted (result i32)))
        (import "" "bad" (func $bad (result i32)))
        (import "" "turns" (func $turns (result i32)))
        (import "" "bad-apart" (func $bad-apart (result i32)))
        (import "" "stuck" (func $stuck (result i32)))
        (import "" "loops" (func $loops (result i32)))
        (import "" "return" (func $return (param i32)))
        (import "" "late" (func $late (result i32)))
        (import "" "then-resume" (func $then-resume (param i32) (result i32)))
        (global $parked (mut i32) (i32.const 0))
        (elem (i32.const 0) func $worker $spinner $trapper $brief $counter)
        (func $callee (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
        (func $worker (param i32)
          (drop (call $callee (i32.const 100)))
          (drop (call $yield))
          (drop (call $yield))
          (drop (call $yield))
          (drop (call $callee (i32.const 200))))
        (func $start-worker (call $resume-later (call $new (i32.const 0) (i32.const 0))))
        (func $steps (export "steps") (result i32)
          (i32.add (call $callee (i32.const 1)) (call $callee (i32.const 2))))
        (func $traps (export "traps") (result i32) (unreachable))
        (func $drops (export "drops") (result i32) (call $drop (i32.const 77)) (i32.const 0))
        (func $yields (export "yields") (result i32)
          (drop (call $callee (i32.const 1)))
          (drop (call $yield))
          (call $callee (i32.const 2)))
        (func $sleeps (export "sleeps") (result i32)
          (drop (call $callee (i32.const 1)))
          (call $suspend))
        (func $threads (export "threads") (result i32)
          (call $start-worker)
          (drop (call $callee (i32.const 1)))
          (drop (call $yield))
          (call $callee (i32.const 2)))
        (func $called-back (export "called-back") (result i32)
          (drop (call $callee (i32.const 1))) (i32.const 1))
        (func $back (export "back") (param i32 i32 i32) (result i32)
          (call $return (call $callee (i32.const 2))) (i32.const 0))
        (func $crowd (export "crowd") (result i32)
          (call $start-worker)
          (call $start-worker)
          (call $yield))
        (func $traps-beside (export "traps-beside") (result i32)
          (call $start-worker)
          (drop (call $yield))
          (unreachable))
        (func $start (param $which i32) (call $resume-later (call $new (local.get $which) (i32.const 0))))
        (func $spinner (param i32) (loop $again (br $again)))
        (func $trapper (param i32) (unreachable))
        (func $brief (param i32) (drop (call $callee (i32.const 300))))
        (func $counter (param i32) (local $i i32)
          (loop $again
            (drop (call $callee (local.get $i)))
            (local.set $i (i32.add (local.get $i) (i32.const 1)))
            (br_if $again (i32.lt_u (local.get $i) (i32.const 2000)))))
        (func $spins (export "spins") (result i32) (loop $again (br $again)) (unreachable))
        (func $spins-beside (export "spins-beside") (result i32) (call $start (i32.const 1)) (call $suspend))
        (func $trapped-beside (export "trapped-beside") (result i32)
          (call $start (i32.const 2)) (call $suspend))
        (func $brief-beside (export "brief-beside") (result i32) (call $start (i32.const 3)) (call $yield))
        (func $lends (export "lends") (result i32)
          (drop (call $yield)) (call $start (i32.const 4)) (call $callee (i32.const 1)))
        (func $posts-beside (export "posts-beside") (result i32)
          (call $start (i32.const 0)) (drop (call $yield)) (call $posted))
        (func $bad-beside (export "bad-beside") (result i32)
          (call $start (i32.const 0)) (drop (call $yield)) (call $bad))
        (func $parks (export "parks") (result i32)
          (global.set $parked (call $new (i32.const 3) (i32.const 0)))
          (call $callee (i32.const 1)))
        (func $switches (result i32) (call $then-resume (global.get $parked)))
        (func $calls-apart (export "calls-apart") (result i32) (call $bad-apart))
        (func $calls-loops (export "calls-loops") (result i32) (call $loops))
        (func $calls-others (export "calls-others") (result i32)
          (drop (call $callee (i32.const 1))) (i32.add (call $posted) (call $turns))))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "suspend" (func $suspend))
        (export "yield" (func $yield))
        (export "drop" (func $drop))
        (export "posted" (func $posted))
        (export "bad" (func $bad))
        (export "turns" (func $turns))
        (export "bad-apart" (func $bad-apart))
        (export "stuck" (func $stuck))
        (export "loops" (func $loops))
        (export "late" (func $late))
        (export "then-resume" (func $then-resume))
        (export "return" (func $return))))))
      (func (export "called-back") async (result u32)
        (canon lift (core func $i "called-back") async (callback (core func $i "back"))))
      (func (export "steps") async (result u32) (canon lift (core func $i "steps")))
      (func (export "traps") async (result u32) (canon lift (core func $i "traps")))
      (func (export "drops") async (result u32) (canon lift (core func $i "drops")))
      (func (export "yields") async (result u32) (canon lift (core func $i "yields")))
      (func (export "sleeps") async (result u32) (canon lift (core func $i "sleeps")))
      (func (export "threads") async (result u32) (canon lift (core func $i "threads")))
      (func (export "crowd") async (result u32) (canon lift (core func $i "crowd")))
      (func (export "traps-beside") async (result u32) (canon lift (core func $i "traps-beside")))
      (func (export "spins") async (result u32) (canon lift (core func $i "spins")))
      (func (export "spins-beside") async (result u32) (canon lift (core func $i "spins-beside")))
      (func (export "trapped-beside") async (result u32) (canon lift (core func $i "trapped-beside")))
      (func (export "brief-beside") async (result u32) (canon lift (core func $i "brief-beside")))
      (func (export "lends") async (result u32) (canon lift (core func $i "lends")))
      (func (export "posts-beside") async (result u32) (canon lift (core func $i "posts-beside")))
      (func (export "bad-beside") async (result u32) (canon lift (core func $i "bad-beside")))
      (func (export "calls-apart") async (result u32) (canon lift (core func $i "calls-apart")))
      (func (export "calls-loops") async (result u32) (canon lift (core func $i "calls-loops")))
      (func (export "calls-others") async (result u32) (canon lift (core func $i "calls-others")))
      (func (export "parks") async (result u32) (canon lift (core func $i "parks")))
      (func (export "plain") (result u32) (canon lift (core func $i "steps")))
    ))" };

    /// A guest whose functions a handler calls to leave something pending behind: `asks` begins a call of the
    /// host's `later`, its result to go to address 64, and waits for it in a set of its own; `reads` begins
    /// to read 4 bytes of the guest's stream to address 128, and waits in the same way.
    /// `makes` makes a stream and `cancels` a call of `later`, which it then cancels, before they wait so.
    /// - `hears` writes 7 to address 64, calls callee, yields, and returns what is at address 64.
    /// - `waits` is `asks`, exported.
    /// - `keeps-then-gets` does what `keeps` does, and calls the host's `get` before it waits.
    /// - `asks-sync` calls `later` and waits in the call, `reads-sync` reads the stream and waits in the
    /// read,
    ///   and `waits-back` waits for `later` between two calls of its callback.
    /// - `streams` makes the stream and calls callee. Then it reads 4 bytes to address 192, cancels that,
    ///   which traps where the end copies already or is in a set, reads again, writes the byte 42 and three
    ///   zeros, and returns what it read, plus 1000 times what is at address 128.
    /// - `served` does it with a stream the host's `get` gives: it calls callee, reads, yields, and returns
    ///   the same sum. `touch` calls callee, for the host to call while it serves that read.
    /// - `futures` makes a future, calls callee, reads it to address 192, writes 42 to it, and returns the
    ///   same sum. `reads-future` and `writes-future` leave a read of it to address 128, and a write of 9,
    ///   pending.
    /// - `owns` makes a resource of another instance, calls callee, and drops the resource, which traps where
    ///   it is lent; `keeps` lends it to a function that suspends for good.
    constexpr auto PendingGuest = std::string_view { R"((component
      (type $s (stream u8))
      (type $f (future u32))
      (import "later" (func $later-host async (result u32)))
      (import "get" (func $get-host (result $s)))
      (component $keeper
        (type $own-type (resource (rep i32)))
        (core func $new (canon resource.new $own-type))
        (core func $suspend (canon thread.suspend))
        (core module $n
          (import "" "new" (func $new (param i32) (result i32)))
          (import "" "suspend" (func $suspend (result i32)))
          (func (export "make") (result i32) (call $new (i32.const 5)))
          (func (export "keep") (param i32) (drop (call $suspend))))
        (core instance $i (instantiate $n (with "" (instance
          (export "new" (func $new)) (export "suspend" (func $suspend))))))
        (export $r "r" (type $own-type))
        (func (export "make") (result (own $r)) (canon lift (core func $i "make")))
        (func (export "keep") async (param "x" (borrow $r)) (canon lift (core func $i "keep"))))
      (instance $k (instantiate $keeper))
      (alias export $k "r" (type $r))
      (core func $make (canon lower (func $k "make")))
      (core func $keep (canon lower (func $k "keep") async))
      (core func $drop (canon resource.drop $r))
      (core module $libc (memory (export "mem") 1))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "mem" (core memory $mem))
      (core func $get (canon lower (func $get-host)))
      (core func $future-new (canon future.new $f))
      (core func $future-read (canon future.read $f async (memory $mem)))
      (core func $future-write (canon future.write $f async (memory $mem)))
      (core func $later (canon lower (func $later-host) async (memory $mem)))
      (core func $later-sync (canon lower (func $later-host) (memory $mem)))
      (core func $read-sync (canon stream.read $s (memory $mem)))
      (core func $return (canon task.return (result u32)))
      (core func $yield (canon thread.yield))
      (core func $set-new (canon waitable-set.new))
      (core func $join (canon waitable.join))
      (core func $wait (canon waitable-set.wait (memory $mem)))
      (core func $stream-new (canon stream.new $s))
      (core func $read (canon stream.read $s async (memory $mem)))
      (core func $write (canon stream.write $s async (memory $mem)))
      (core func $cancel-read (canon stream.cancel-read $s))
      (core func $cancel (canon subtask.cancel))
      (core module $m
        (import "" "mem" (memory 1))
        (import "" "later" (func $later (param i32) (result i32)))
        (import "" "yield" (func $yield (result i32)))
        (import "" "set-new" (func $set-new (result i32)))
        (import "" "join" (func $join (param i32 i32)))
        (import "" "wait" (func $wait (param i32 i32) (result i32)))
        (import "" "stream-new" (func $stream-new (result i64)))
        (import "" "read" (func $read (param i32 i32 i32) (result i32)))
        (import "" "write" (func $write (param i32 i32 i32) (result i32)))
        (import "" "cancel-read" (func $cancel-read (param i32) (result i32)))
        (import "" "get" (func $get (result i32)))
        (import "" "future-new" (func $future-new (result i64)))
        (import "" "future-read" (func $future-read (param i32 i32) (result i32)))
        (import "" "future-write" (func $future-write (param i32 i32) (result i32)))
        (import "" "make" (func $make (result i32)))
        (import "" "keep" (func $keep (param i32) (result i32)))
        (import "" "drop" (func $drop (param i32)))
        (import "" "later-sync" (func $later-sync (result i32)))
        (import "" "read-sync" (func $read-sync (param i32 i32 i32) (result i32)))
        (import "" "return" (func $return (param i32)))
        (import "" "cancel" (func $cancel (param i32) (result i32)))
        (global $resource (mut i32) (i32.const 0))
        (global $readable (mut i32) (i32.const 0))
        (global $writable (mut i32) (i32.const 0))
        (func $callee (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
        (func $waits-for (param $waitable i32) (result i32) (local $set i32)
          (local.set $set (call $set-new))
          (call $join (local.get $waitable) (local.get $set))
          (call $wait (local.get $set) (i32.const 80)))
        (func $asks (export "waits") (result i32) (call $waits-for (i32.shr_u (call $later (i32.const 64)) (i32.const 4))))
        (func $asks-sync (export "asks-sync") (result i32) (call $later-sync))
        (func $reads-sync (export "reads-sync") (result i32)
          (call $keep-ends (call $stream-new))
          (call $read-sync (global.get $readable) (i32.const 128) (i32.const 4)))
        (func $waits-back (export "waits-back") (result i32) (local $set i32)
          (local.set $set (call $set-new))
          (call $join (i32.shr_u (call $later (i32.const 64)) (i32.const 4)) (local.get $set))
          (i32.or (i32.shl (local.get $set) (i32.const 4)) (i32.const 2)))
        (func $back (export "back") (param i32 i32 i32) (result i32)
          (call $return (i32.const 0)) (i32.const 0))
        (func $makes (result i32) (drop (call $stream-new)) (call $asks))
        (func $cancels (result i32) (call $cancel (i32.shr_u (call $later (i32.const 64)) (i32.const 4))))
        (func $reads (result i32)
          (drop (call $read (global.get $readable) (i32.const 128) (i32.const 4)))
          (call $waits-for (global.get $readable)))
        (func $reads-future (result i32)
          (drop (call $future-read (global.get $readable) (i32.const 128)))
          (call $waits-for (global.get $readable)))
        (func $writes-future (result i32)
          (i32.store (i32.const 260) (i32.const 9))
          (drop (call $future-write (global.get $writable) (i32.const 260)))
          (call $waits-for (global.get $writable)))
        (func $keeps (result i32)
          (call $waits-for (i32.shr_u (call $keep (global.get $resource)) (i32.const 4))))
        (func $keeps-then-gets (result i32) (local $kept i32)
          (local.set $kept (i32.shr_u (call $keep (global.get $resource)) (i32.const 4)))
          (drop (call $get))
          (call $waits-for (local.get $kept)))
        (func $keep-ends (param $both i64)
          (global.set $readable (i32.wrap_i64 (local.get $both)))
          (global.set $writable (i32.wrap_i64 (i64.shr_u (local.get $both) (i64.const 32)))))
        (func $sum (result i32)
          (i32.add (i32.load (i32.const 192)) (i32.mul (i32.load (i32.const 128)) (i32.const 1000))))
        (func $touch (export "touch") (result i32) (call $callee (i32.const 1)))
        (func $served (export "served") (result i32)
          (global.set $readable (call $get))
          (drop (call $callee (i32.const 1)))
          (drop (call $read (global.get $readable) (i32.const 192) (i32.const 4)))
          (drop (call $yield))
          (call $sum))
        (func $futures (export "futures") (result i32)
          (call $keep-ends (call $future-new))
          (drop (call $callee (i32.const 1)))
          (drop (call $future-read (global.get $readable) (i32.const 192)))
          (i32.store (i32.const 256) (i32.const 42))
          (drop (call $future-write (global.get $writable) (i32.const 256)))
          (call $sum))
        (func $owns (export "owns") (result i32)
          (global.set $resource (call $make))
          (drop (call $callee (i32.const 1)))
          (call $drop (global.get $resource))
          (i32.const 42))
        (func $hears (export "hears") (result i32)
          (i32.store (i32.const 64) (i32.const 7))
          (drop (call $callee (i32.const 1)))
          (drop (call $yield))
          (i32.load (i32.const 64)))
        (func $streams (export "streams") (result i32)
          (call $keep-ends (call $stream-new))
          (drop (call $callee (i32.const 1)))
          (drop (call $read (global.get $readable) (i32.const 192) (i32.const 4)))
          (drop (call $cancel-read (global.get $readable)))
          (drop (call $read (global.get $readable) (i32.const 192) (i32.const 4)))
          (i32.store (i32.const 256) (i32.const 42))
          (drop (call $write (global.get $writable) (i32.const 256) (i32.const 4)))
          (call $sum)))
      (core instance $i (instantiate $m (with "" (instance
        (export "mem" (memory $mem))
        (export "later" (func $later))
        (export "yield" (func $yield))
        (export "set-new" (func $set-new))
        (export "join" (func $join))
        (export "wait" (func $wait))
        (export "stream-new" (func $stream-new))
        (export "read" (func $read))
        (export "write" (func $write))
        (export "cancel-read" (func $cancel-read))
        (export "get" (func $get))
        (export "future-new" (func $future-new))
        (export "future-read" (func $future-read))
        (export "future-write" (func $future-write))
        (export "make" (func $make))
        (export "keep" (func $keep))
        (export "drop" (func $drop))
        (export "later-sync" (func $later-sync))
        (export "read-sync" (func $read-sync))
        (export "cancel" (func $cancel))
        (export "return" (func $return))))))
      (func (export "asks-sync") async (result u32) (canon lift (core func $i "asks-sync")))
      (func (export "reads-sync") async (result u32) (canon lift (core func $i "reads-sync")))
      (func (export "waits-back") async (result u32)
        (canon lift (core func $i "waits-back") async (callback (core func $i "back"))))
      (func (export "waits") async (result u32) (canon lift (core func $i "waits")))
      (func (export "hears") async (result u32) (canon lift (core func $i "hears")))
      (func (export "streams") async (result u32) (canon lift (core func $i "streams")))
      (func (export "served") async (result u32) (canon lift (core func $i "served")))
      (func (export "touch") (result u32) (canon lift (core func $i "touch")))
      (func (export "futures") async (result u32) (canon lift (core func $i "futures")))
      (func (export "owns") async (result u32) (canon lift (core func $i "owns")))
    ))" };

    /// A guest of two instances: `below` has nothing that may wait, so its function `asks-host` runs on the
    /// host's stack; it calls `low`, and the host's `get`. `yields` of the other, exported as
    /// `above-yields`, calls `high` and yields.
    constexpr auto NestingGuest = std::string_view { R"((component
      (type $s (stream u8))
      (import "get" (func $get-host (result $s)))
      (component $below
        (type $s (stream u8))
        (import "get" (func $get-host (result $s)))
        (core func $get (canon lower (func $get-host)))
        (core module $m
          (import "" "get" (func $get (result i32)))
          (func $low)
          (func $asks-host (export "asks-host") (result i32) (call $low) (call $get)))
        (core instance $i (instantiate $m (with "" (instance (export "get" (func $get))))))
        (func (export "asks-host") (result u32) (canon lift (core func $i "asks-host"))))
      (component $above
        (core func $yield (canon thread.yield))
        (core module $m
          (import "" "yield" (func $yield (result i32)))
          (func $high)
          (func $yields (export "yields") (result i32) (call $high) (call $yield)))
        (core instance $i (instantiate $m (with "" (instance (export "yield" (func $yield))))))
        (func (export "yields") async (result u32) (canon lift (core func $i "yields"))))
      (instance $b (instantiate $below (with "get" (func $get-host))))
      (instance $a (instantiate $above))
      (export "asks-host" (func $b "asks-host"))
      (export "above-yields" (func $a "yields"))
    ))" };

    /// A guest of two threads that hand each other arrays of the GC heap: `hands` starts one that runs
    /// `takes-turns`, runs it too, waits for the other, and returns a hash of what each read, in its order.
    /// An array is kept in a local and another among the operands while the thread waits for its turn, and
    /// ten are garbage each time.
    constexpr auto HandingGuest = std::string_view { R"((component
      (core type $start (func (param i32)))
      (core module $libc (table (export "t") 1 funcref))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $yield (canon thread.yield))
      (core module $m
        (type $array (array (mut i32)))
        (import "" "t" (table 1 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "yield" (func $yield (result i32)))
        (elem (i32.const 0) func $takes-turns)
        (global $hand (mut (ref null $array)) (ref.null $array))
        (global $hash (mut i32) (i32.const 0))
        (global $ended (mut i32) (i32.const 0))
        (func $mix (param i32)
          (global.set $hash (i32.add (i32.mul (global.get $hash) (i32.const 31)) (local.get 0))))
        (func $takes-turns (param $who i32)
          (local $turn i32) (local $made i32) (local $kept (ref null $array))
          (loop $again
            (local.set $kept (array.new $array
              (i32.add (i32.mul (local.get $who) (i32.const 1000)) (local.get $turn)) (i32.const 250)))
            (local.set $made (i32.const 0))
            (loop $more
              (drop (array.new_default $array (i32.const 250)))
              (local.set $made (i32.add (local.get $made) (i32.const 1)))
              (br_if $more (i32.lt_u (local.get $made) (i32.const 9))))
            (call $mix (array.get $array (array.new $array (local.get $who) (i32.const 250)) (call $yield)))
            (if (i32.eqz (ref.is_null (global.get $hand)))
              (then (call $mix (array.get $array (global.get $hand) (i32.const 249)))))
            (global.set $hand (local.get $kept))
            (call $mix (array.get $array (local.get $kept) (i32.const 1)))
            (local.set $turn (i32.add (local.get $turn) (i32.const 1)))
            (br_if $again (i32.lt_u (local.get $turn) (i32.const 8))))
          (global.set $ended (i32.add (global.get $ended) (i32.const 1))))
        (func $hands (export "hands") (result i32)
          (call $resume-later (call $new (i32.const 0) (i32.const 1)))
          (call $takes-turns (i32.const 2))
          (loop $again
            (drop (call $yield))
            (br_if $again (i32.lt_u (global.get $ended) (i32.const 2))))
          (global.get $hash)))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "yield" (func $yield))))))
      (func (export "hands") async (result u32) (canon lift (core func $i "hands")))
    ))" };

    /// A guest that waits in one thread, with frames, locals and operands to read, while another, `beside`,
    /// runs. Each export starts that one and waits.
    /// - `nests` has 3 on its operand stack and calls `inner`, which has the locals 11 and 9 and the operands
    ///   21 and 2.5, and yields.
    /// - `tails` has 4 there and calls `tail`, whose place the yield takes by a tail call.
    /// - `gone` has a yield take its own place.
    /// - `indirect` and `by-ref` have 6 and 7 there and yield by call_indirect and call_ref.
    /// - `atomic` has 5 there and waits in memory.atomic.wait32, until `beside` notifies it; `atomic64` has 8
    ///   and waits in memory.atomic.wait64.
    constexpr auto WaitingGuest = std::string_view { R"((component
      (core type $start (func (param i32)))
      (core module $libc (table (export "t") 1 funcref))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $yield (canon thread.yield))
      (core module $m
        (import "" "t" (table 1 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "yield" (func $yield (result i32)))
        (type $get (func (result i32)))
        (table $own 1 funcref)
        (elem (table $own) (i32.const 0) func $yield)
        (memory 1 1 shared)
        (elem (i32.const 0) func $beside)
        (func $beside (param i32) (drop (memory.atomic.notify (i32.const 0) (i32.const 1))))
        (func $begin (call $resume-later (call $new (i32.const 0) (i32.const 0))))
        (func $inner (param i32) (result i32) (local i64)
          (local.set 1 (i64.const 9))
          (i32.const 21) (f64.const 2.5) (drop (call $yield)) (drop))
        (func $nests (export "nests") (result i32)
          (call $begin) (i32.add (i32.const 3) (call $inner (i32.const 11))))
        (func $tail (param i32) (result i32) (return_call $yield))
        (func $tails (export "tails") (result i32)
          (call $begin) (i32.add (i32.const 4) (call $tail (i32.const 12))))
        (func $gone (export "gone") (result i32) (call $begin) (return_call $yield))
        (func $indirect (export "indirect") (result i32)
          (call $begin) (i32.add (i32.const 6) (call_indirect $own (type $get) (i32.const 0))))
        (func $by-ref (export "by-ref") (result i32)
          (call $begin) (i32.add (i32.const 7) (call_ref $get (ref.func $yield))))
        (func $atomic (export "atomic") (result i32)
          (call $begin)
          (i32.add (i32.const 5) (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1))))
        (func $atomic64 (export "atomic64") (result i32)
          (call $begin)
          (i32.add (i32.const 8) (memory.atomic.wait64 (i32.const 0) (i64.const 0) (i64.const -1)))))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "yield" (func $yield))))))
      (func (export "nests") async (result u32) (canon lift (core func $i "nests")))
      (func (export "tails") async (result u32) (canon lift (core func $i "tails")))
      (func (export "gone") async (result u32) (canon lift (core func $i "gone")))
      (func (export "indirect") async (result u32) (canon lift (core func $i "indirect")))
      (func (export "by-ref") async (result u32) (canon lift (core func $i "by-ref")))
      (func (export "atomic") async (result u32) (canon lift (core func $i "atomic")))
      (func (export "atomic64") async (result u32) (canon lift (core func $i "atomic64")))
    ))" };

    /// A guest whose `keeps` waits with a box of 42 in a local and among its operands, and an exception in
    /// another local that carries a third, while `beside` runs; it returns the sum of the first two. The
    /// table has {} slots, for a collection to poll in before it comes to any frame.
    constexpr auto KeepingGuest = std::string_view { R"((component
      (core type $start (func (param i32)))
      (core module $libc (table (export "t") 1 funcref))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $yield (canon thread.yield))
      (core module $m
        (type $box (struct (field i32)))
        (import "" "t" (table 1 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "yield" (func $yield (result i32)))
        (tag $oops (param (ref $box)))
        (table {} (ref null $box) (struct.new $box (i32.const 9)))
        (elem (table 0) (i32.const 0) func $beside)
        (func $beside (param i32))
        (func $keeps (export "keeps") (result i32) (local $box (ref null $box)) (local $exn exnref)
          (call $resume-later (call $new (i32.const 0) (i32.const 0)))
          ;; Garbage below, so that a collection moves what is kept.
          (drop (struct.new $box (i32.const 0)))
          (local.set $box (struct.new $box (i32.const 42)))
          (local.set $exn (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (throw $oops (struct.new $box (i32.const 42))))
            (unreachable)))
          (local.get $box)
          (drop (call $yield))
          (struct.get $box 0)
          (i32.add (struct.get $box 0 (local.get $box)))))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "yield" (func $yield))))))
      (func (export "keeps") async (result u32) (canon lift (core func $i "keeps")))
    ))" };

    /// A guest whose start function makes a thread that nobody resumes: no call of an export made it.
    constexpr auto StartingGuest = std::string_view { R"((component
      (core type $start (func (param i32)))
      (core module $libc (table (export "t") 1 funcref))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $yield (canon thread.yield))
      (core module $m
        (import "" "t" (table 1 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "yield" (func $yield (result i32)))
        (elem (i32.const 0) func $beside)
        (func $beside (param i32))
        (func $begin (drop (call $new (i32.const 0) (i32.const 0))))
        (start $begin)
        (func (export "yields") (result i32) (call $yield)))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "yield" (func $yield))))))
      (func (export "yields") async (result u32) (canon lift (core func $i "yields")))
    ))" };

    /// KeepingGuest with a table so long that a collection interrupted pauses in it.
    [[nodiscard]] std::string keepingGuest()
    {
        auto const slots = 4 * (garbagecollection::CollectionPollItems + 64);
        return std::vformat(KeepingGuest, std::make_format_args(slots));
    }

    /// The i32 in the box that @p value, read at a stop of @p guest, refers to (REQUIRE: it does).
    [[nodiscard]] uint32_t boxed(debug::PausedGuest& guest, debug::DebugValue const& value)
    {
        auto const field =
            guest.structField(std::get<isoline::api::Ref>(std::get<isoline::api::Value>(value)), 0);
        REQUIRE(field.has_value());
        return std::get<isoline::api::I32>(std::get<isoline::api::Value>(*field)).bits;
    }

    /// The host function `later`: it keeps its completions for the test to settle.
    class Later final: public IAsyncHostComponentFunction
    {
      public:
        [[nodiscard]] std::expected<void, isoline::api::HostFailure> start(
            HostComponentContext& /*context*/,
            canonical::Values /*args*/,
            std::shared_ptr<IHostCompletion> completion) noexcept override
        {
            completions.push_back(std::move(completion));
            return {};
        }

        std::vector<std::shared_ptr<IHostCompletion>> completions; ///< Of every call, unsettled.
    };

    /// The producer of the stream `get` gives: a test's body answers.
    class Producer final: public IStreamProducer<uint8_t>
    {
      public:
        using Answer = std::expected<Progress, isoline::api::HostFailure>;

        [[nodiscard]] Answer produce(HostComponentContext& /*context*/,
                                     Destination<uint8_t>& destination,
                                     Finish finish,
                                     Waker const& waker) noexcept override
        {
            return body(destination, finish, waker);
        }

        std::function<Answer(Destination<uint8_t>&, Finish, Waker const&)> body; ///< Set by the test.
    };

    /// The guest under a debugger, in a store.
    struct Program
    {
        explicit Program(interpreter::Dispatch dispatch,
                         debug::DebuggerOptions const& options = {},
                         std::string_view text = Guest,
                         isoline::api::StoreLimits const& limits = { .maxSteps = testing::DebuggedSteps },
                         isoline::api::DebugCode code = isoline::api::DebugCode::Emitted):
            guest { dispatch, options, testing::StopText::AllFrames, limits, code },
            config { .features = runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Interpreter)
                                     .features.with(ComponentFeature::Threading)
                                     .with(ComponentFeature::MoreAsyncBuiltins),
                     .debugger = code == isoline::api::DebugCode::Emitted ? &guest.debugger : nullptr },
            component { guest.load(runtime::testing::componentOfText(text), config) }
        {
        }

        /// Makes the store and instantiates the component, whose breakpoints are set by then.
        void start()
        {
            auto made = ComponentStore::create(guest.engine, guest.allocator, config);
            REQUIRE(made.has_value());
            store.emplace(std::move(*made));
            auto linker = Linker { config };
            REQUIRE(linker
                        .defineAsyncFunction(
                            "later",
                            FunctionTypeSpec { .params = {},
                                               .result = testing::primitive(linker, types::ValueKind::U32),
                                               .asyncness = binary::Asyncness::Async },
                            later)
                        .has_value());
            auto const spec = typed::functionType<HostStream<uint8_t>()>(linker);
            REQUIRE(spec.has_value());
            REQUIRE(linker
                        .defineFunction("get",
                                        *spec,
                                        typed::makeTypedHostFunction<HostStream<uint8_t>()>(
                                            [this](HostComponentContext& context) noexcept {
                                                if (onGet)
                                                    onGet();
                                                return HostStream<uint8_t>::create(context.store(), producer)
                                                    .transform_error([](ComponentCallError const&) {
                                                        return runtime::testing::embedderFailure();
                                                    });
                                            }))
                        .has_value());
            instance.emplace(testing::instanceOf(store->instantiate(component, linker)));
        }

        /// Starts the export @p name, after start() where that was not called yet.
        [[nodiscard]] std::expected<PendingCall, ComponentCallError> call(std::string_view name)
        {
            if (!store)
                start();
            auto const function = testing::lookup(*instance, name);
            REQUIRE(function.has_value());
            auto arguments = instance->argumentsFor(*function);
            REQUIRE(arguments.has_value());
            auto const built = arguments->finish();
            REQUIRE(built.has_value());
            return store->callAsync(*function, *built);
        }

        /// Turns the store's loop until nothing moves.
        /// @return The failure of a turn, if one failed.
        std::optional<ComponentCallError> drive()
        {
            for ([[maybe_unused]] auto const turn: std::views::iota(0, 100))
            {
                ++turns;
                if (betweenTurns)
                    betweenTurns();
                auto const ticked = store->tick();
                if (!ticked)
                    return ticked.error();
                if (*ticked != TickResult::Ran)
                    return std::nullopt;
            }
            FAIL("the store kept moving");
            return std::nullopt;
        }

        /// What the store says its threads do.
        [[nodiscard]] std::vector<GuestThreadState> threads() const
        {
            auto states = std::vector<GuestThreadState> {};
            for (auto const& thread: store->threads())
                states.push_back(thread.state);
            return states;
        }

        DebuggedComponent guest;
        ComponentConfig config;
        Component component;
        std::shared_ptr<Later> later = std::make_shared<Later>(); ///< The host's function of that name.
        std::shared_ptr<Producer> producer = std::make_shared<Producer>(); ///< Of the stream of `get`.
        std::function<void()> betweenTurns {}; ///< What drive() does before each turn, if anything.
        std::size_t turns = 0;                 ///< Of the store's loop, by drive().
        std::function<void()> onGet {};        ///< What `get` does first, if anything.
        std::optional<ComponentStore> store {};
        std::optional<ComponentInstance> instance {};
    };

    /// @p count answers of @p kind.
    [[nodiscard]] std::deque<Resume> answers(std::size_t count, ResumeKind kind)
    {
        return std::deque<Resume>(count, Resume { .kind = kind });
    }

    using States = std::vector<GuestThreadState>;

    /// The functions of the guest's core module that a handler calls, by index: its imports and `callee`.
    constexpr auto SuspendFunction = uint32_t { 2 };
    constexpr auto YieldFunction = uint32_t { 3 };
    constexpr auto DropFunction = uint32_t { 4 };
    constexpr auto BadFunction = uint32_t { 6 };
    constexpr auto TurnsFunction = uint32_t { 7 };
    constexpr auto BadApartFunction = uint32_t { 8 };
    constexpr auto StuckFunction = uint32_t { 9 };
    constexpr auto LateFunction = uint32_t { 11 };

    /// What a call by a handler came to.
    struct HandlerCall
    {
        bool hasEnded = false; ///< It succeeded.
        std::optional<debug::GuestCallError> error {};
        std::vector<isoline::api::Value> results {};
    };

    /// Calls function @p index of the stopped instance.
    [[nodiscard]] HandlerCall callAtStop(debug::PausedGuest& paused,
                                         uint32_t index,
                                         std::vector<isoline::api::Value> const& arguments = {})
    {
        auto const function = paused.function(paused.frames().front().instance, index);
        if (!function)
            return {};
        auto results = std::vector<isoline::api::Value>(index == DropFunction ? 0 : 1);
        auto called = paused.call(*function, arguments, results, { .steps = 200 });
        if (!called)
            return HandlerCall { .error = std::move(called.error()) };
        return HandlerCall { .hasEnded = true, .results = std::move(results) };
    }
} // namespace

TEST_CASE("ComponentDebug.aDebuggerTheStoreCannotHaveIsRefused", "[debug]")
{
    struct Observer final: isoline::api::IPollObserver
    {
        void onPoll(isoline::api::PollSite /*site*/) noexcept override {}
    };
    auto program = Program { isoline::api::availableDispatches().front() };
    auto& guest = program.guest;
    auto refusal = [&](isoline::api::Engine const& engine, isoline::api::IPollObserver* observer = nullptr) {
        auto const made = ComponentStore::create(engine, guest.allocator, program.config, nullptr, observer);
        return made ? std::nullopt : std::optional { made.error() };
    };

    auto const production = isoline::api::Engine { isoline::api::EngineConfig {
        .engine = isoline::api::ExecutionEngine::Interpreter } };
    CHECK(refusal(production) == isoline::api::StoreError::DebugCodeMissing);
    auto observer = Observer {};
    CHECK(refusal(guest.engine, &observer) == isoline::api::StoreError::DebuggerWithObserver);
    program.start();
    CHECK(refusal(guest.engine) == isoline::api::StoreError::DebuggerInUse);
    // A refusal takes nothing: once the store is gone the debugger is free again.
    program.instance.reset();
    program.store.reset();
    CHECK_FALSE(refusal(guest.engine).has_value());
    // Without a debugger nothing is refused.
    CHECK(ComponentStore::create(production, guest.allocator, ComponentConfig {}, nullptr, &observer)
              .has_value());
}

TEST_CASE("ComponentDebug.breakpointsAndStepsInACoreModule", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "steps");
    program.guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
        CHECK(program.threads() == States { GuestThreadState::Running });
        CHECK(program.store->trapMessage().empty());
        return std::nullopt;
    };
    // To the call, into it, out of it, over the next constant and the next call, and on.
    program.guest.resumes = { { .kind = ResumeKind::StepIn },
                              { .kind = ResumeKind::StepIn },
                              { .kind = ResumeKind::StepOut },
                              { .kind = ResumeKind::StepOver },
                              { .kind = ResumeKind::StepOver } };
    auto pending = program.call("steps");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(program.guest.events
          == Events { "Breakpoint steps",
                      "Step steps",
                      "Step callee steps",
                      "Step steps",
                      "Step steps",
                      "Step steps" });
    CHECK(program.threads().empty());
}

TEST_CASE("ComponentDebug.aTrapStopsOnceAndSaysWhy", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    struct Row
    {
        std::string_view name;
        isoline::api::TrapCode code;
        std::string message;
    };
    auto const row =
        GENERATE(Row { .name = "traps", .code = isoline::api::TrapCode::Unreachable, .message = "" },
                 Row { .name = "drops",
                       .code = isoline::api::TrapCode::HostTrap,
                       .message = "unknown handle index 77" });
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        auto const trap = paused.trap();
        CHECK((trap.has_value() && trap->code == row.code));
        CHECK(program.store->trapMessage() == row.message);
        return std::nullopt;
    };
    std::ignore = program.call(row.name);
    std::ignore = program.drive();
    CHECK(program.store->isLockedDown());
    CHECK(program.guest.events == Events { std::string { "Trap " } + std::string { row.name } });
    CHECK(program.store->trapMessage().empty());
}

TEST_CASE("ComponentDebug.betweenTwoTurnsTheStoreIsIdle", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    auto pending = program.call("yields");
    REQUIRE(pending.has_value());
    REQUIRE(pending->state() == PendingState::Running);
    CHECK(program.threads() == States { GuestThreadState::Ready });
    // Set while a call is in progress, whose code goes on into the breakpoint.
    program.guest.breakAt(program.component, "callee");
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(program.guest.events == Events { "Breakpoint callee yields" });
}

TEST_CASE("ComponentDebug.aReadyThreadBesideAWaitingOneIsNoWaitForTheHost", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    // The first thread, the older one, suspended for good; the second has not had its turn.
    auto const pending = program.call("spins-beside");
    REQUIRE(pending.has_value());
    CHECK(pending->state() == PendingState::Running);
    CHECK(program.threads() == States { GuestThreadState::Suspended, GuestThreadState::Ready });
}

TEST_CASE("ComponentDebug.aStepGoesOnThroughAWait", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "yields");
    // const, call callee, drop, call yield, drop: each a step over, the fourth ending in a later turn.
    program.guest.resumes = answers(5, ResumeKind::StepOver);
    auto pending = program.call("yields");
    REQUIRE(pending.has_value());
    CHECK(program.guest.events.size() == 4);
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(
        program.guest.events
        == Events {
            "Breakpoint yields", "Step yields", "Step yields", "Step yields", "Step yields", "Step yields" });
}

TEST_CASE("ComponentDebug.endingAWaitingComponentIsNoStop", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    // As a session does that ends: a request too, for a guest that runs.
    auto const pauses = GENERATE(false, true);
    auto pending = program.call("sleeps");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    REQUIRE(pending->state() == PendingState::Running);
    CHECK(program.threads() == States { GuestThreadState::Suspended });
    program.guest.breakAt(program.component, "callee");
    if (pauses)
        program.guest.debugger.requestPause();
    program.store.reset();
    CHECK(program.guest.events.empty());
}

TEST_CASE("ComponentDebug.terminateAtAStop", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.breakAt(program.component, "callee");
    program.guest.resumes = answers(1, ResumeKind::Terminate);
    auto const pending = program.call("steps");
    auto const failure = pending ? program.drive() : std::optional { pending.error() };
    REQUIRE(failure.has_value());
    CHECK(failure->failure == ComponentCallFailure::Interrupted);
    CHECK(program.store->isLockedDown());
    CHECK(program.guest.events == Events { "Breakpoint callee steps" });
}

TEST_CASE("ComponentDebug.everyThreadStopsWithItsOwnStack", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    auto& guest = program.guest;

    SECTION("breakpoints")
    {
        guest.breakAt(program.component, "callee");
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(guest.events
              == Events { "Breakpoint callee threads",
                          "Breakpoint callee worker",
                          "Breakpoint callee threads",
                          "Breakpoint callee worker" });
    }
    SECTION("a step over the wait ends in the first thread, with the second's frames standing")
    {
        guest.breakAt(program.component, "threads");
        // Nine instructions: every one is stepped to, though the second thread runs within the fifth.
        guest.resumes = answers(100, ResumeKind::StepOver);
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(guest.events
              == Events { "Breakpoint threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads" });
    }
    SECTION("a step ends with the first thread's call, and does not go on in the second")
    {
        guest.breakAt(program.component, "threads");
        guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
            return Resume { .kind = ResumeKind::StepIn };
        };
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        // The second goes on after it, and ends.
        CHECK(program.threads().empty());
        CHECK(std::ranges::none_of(guest.events,
                                   [](std::string const& event) { return event.ends_with(" worker"); }));
    }
    SECTION("two threads beside the first, turn by turn")
    {
        guest.breakAt(program.component, "callee");
        auto pending = program.call("crowd");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(program.threads().empty());
        CHECK(guest.events
              == Events { "Breakpoint callee worker",
                          "Breakpoint callee worker",
                          "Breakpoint callee worker",
                          "Breakpoint callee worker" });
    }
    SECTION("terminating either ends the component, and the other's unwinding is no stop")
    {
        guest.breakAt(program.component, "callee");
        auto const before = GENERATE(as<std::size_t> {}, 1, 2);
        guest.resumes = answers(before, ResumeKind::Continue);
        guest.resumes.push_back({ .kind = ResumeKind::Terminate });
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        auto const failure = program.drive();
        REQUIRE(failure.has_value());
        CHECK(failure->failure == ComponentCallFailure::Interrupted);
        auto expected = Events { "Breakpoint callee threads", "Breakpoint callee worker" };
        if (before == 2)
            expected.emplace_back("Breakpoint callee threads");
        CHECK(guest.events == expected);
    }
    SECTION("a trap beside a waiting thread is one stop, after which no guest code runs")
    {
        guest.breakAt(program.component, "callee");
        auto pending = program.call("traps-beside");
        REQUIRE(pending.has_value());
        CHECK(program.drive().has_value());
        CHECK(guest.events == Events { "Breakpoint callee worker", "Trap traps-beside" });
    }
}

TEST_CASE("ComponentDebug.aPauseEndsALoopInWhicheverThreadRuns", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    auto& guest = program.guest;
    guest.resumes = answers(1, ResumeKind::Terminate);
    auto failure = std::optional<ComponentCallError> {};

    SECTION("the only thread")
    {
        program.start();
        guest.debugger.requestPause();
        auto const pending = program.call("spins");
        failure = pending ? program.drive() : std::optional { pending.error() };
        CHECK(guest.events == Events { "Pause spins" });
    }
    SECTION("a second one, while the first waits")
    {
        auto const pending = program.call("spins-beside");
        REQUIRE(pending.has_value());
        guest.debugger.requestPause();
        failure = program.drive();
        CHECK(guest.events == Events { "Pause spinner" });
    }
    SECTION("the one of a call that the first waits for, which ends with it and is no stop")
    {
        program.start();
        guest.debugger.requestPause();
        guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            // Asked anew in the first thread, for the second to answer once it runs.
            if (paused.reason() == debug::StopReason::Pause && guest.events.back() != "Pause loops")
                guest.debugger.requestPause();
            else
                return Resume { .kind = ResumeKind::Terminate };
            return Resume { .kind = ResumeKind::Proceed };
        };
        auto const pending = program.call("calls-loops");
        failure = pending ? program.drive() : std::optional { pending.error() };
        CHECK(guest.events.back() == "Pause loops");
    }
    REQUIRE(failure.has_value());
    CHECK(failure->failure == ComponentCallFailure::Interrupted);
    CHECK(program.store->isLockedDown());
}

TEST_CASE("ComponentDebug.aSecondThreadGoesOnFromAPause", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    // Proceed answers the request as well. A step out of a thread's outermost function ends unreported.
    auto const kind =
        GENERATE(ResumeKind::Continue, ResumeKind::Proceed, ResumeKind::StepIn, ResumeKind::StepOut);
    program.guest.resumes = answers(1, kind);
    program.guest.answer = [](debug::PausedGuest& paused) -> std::optional<Resume> {
        CHECK(paused.answersPauseRequest() == (paused.reason() == debug::StopReason::Pause));
        return std::nullopt;
    };
    auto pending = program.call("brief-beside");
    REQUIRE(pending.has_value());
    program.guest.debugger.requestPause();
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(
        program.guest.events
        == (kind == ResumeKind::StepIn ? Events { "Pause brief", "Step brief" } : Events { "Pause brief" }));
}

TEST_CASE("ComponentDebug.aTrapOfASecondThreadIsAStopOfItsOwn", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.resumes = answers(1, GENERATE(ResumeKind::Continue, ResumeKind::Terminate));
    auto const isTerminated = program.guest.resumes.front().kind == ResumeKind::Terminate;
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        CHECK((paused.trap() && paused.trap()->code == isoline::api::TrapCode::Unreachable));
        return std::nullopt;
    };
    auto pending = program.call("trapped-beside");
    REQUIRE(pending.has_value());
    auto const failure = program.drive();
    REQUIRE(failure.has_value());
    CHECK(failure->failure
          == (isTerminated ? ComponentCallFailure::Interrupted : ComponentCallFailure::Trap));
    // And the first thread's unwinding is none.
    CHECK(program.guest.events == Events { "Trap trapper" });
}

TEST_CASE("ComponentDebug.aThreadsCallsAreToldFromAnothers", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    auto& guest = program.guest;

    SECTION("a step goes on though the second thread's call ends within it")
    {
        guest.breakAt(program.component, "brief-beside");
        guest.resumes = answers(100, ResumeKind::StepOver);
        auto pending = program.call("brief-beside");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        // The constant, the calls of start and yield, and the end.
        CHECK(guest.events
              == Events {
                  "Breakpoint brief-beside", "Step brief-beside", "Step brief-beside", "Step brief-beside" });
    }
    SECTION("a step out of a nested call does not end in the next call of the same host function")
    {
        guest.breakAt(program.component, "posted");
        guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            // Until it is back in the caller.
            return Resume { .kind =
                                paused.frames().size() > 1 ? ResumeKind::StepOver : ResumeKind::Continue };
        };
        auto pending = program.call("posts-beside");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(guest.events
              == Events { "Breakpoint posted host posts-beside",
                          "Step posted host posts-beside",
                          "Step posted host posts-beside",
                          "Step posted host posts-beside",
                          "Step posts-beside" });
    }
    SECTION("a trap that ends two nested calls is one stop")
    {
        auto pending = program.call("bad-beside");
        REQUIRE(pending.has_value());
        CHECK(program.drive().has_value());
        CHECK(guest.events == Events { "Trap bad host bad-beside" });
    }
    SECTION("so is one that ends the thread of a call and then its caller")
    {
        auto pending = program.call("calls-apart");
        CHECK((!pending || program.drive().has_value()));
        CHECK(guest.events == Events { "Trap bad-apart" });
    }
}

TEST_CASE("ComponentDebug.aStepIsItsThreads", "[debug]")
{
    /// How the guest goes on from a breakpoint in the thread that `brief-beside` yields to, reached while a
    /// step over that yield is in progress, and what stops then.
    struct Row
    {
        ResumeKind kind;
        std::size_t times;
        Events events;
    };
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto const row = GENERATE(
        // The step that was in progress goes on after Proceed alone.
        Row { .kind = ResumeKind::Proceed, .times = 1, .events = { "Step brief-beside" } },
        Row { .kind = ResumeKind::Continue, .times = 1, .events = {} },
        Row { .kind = ResumeKind::StepOut, .times = 1, .events = {} },
        // The call, the drop and the end; the last step ends with the thread, not in another.
        Row { .kind = ResumeKind::StepOver,
              .times = 10,
              .events = { "Step brief", "Step brief", "Step brief" } },
        Row { .kind = ResumeKind::StepIn, .times = 2, .events = { "Step brief", "Step callee brief" } });
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "brief-beside");
    program.guest.breakAt(program.component, "brief");
    program.guest.resumes = answers(3, ResumeKind::StepOver);
    program.guest.resumes.insert(program.guest.resumes.end(), row.times, Resume { .kind = row.kind });
    auto pending = program.call("brief-beside");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    auto expected =
        Events { "Breakpoint brief-beside", "Step brief-beside", "Step brief-beside", "Breakpoint brief" };
    expected.insert(expected.end(), row.events.begin(), row.events.end());
    CHECK(program.guest.events == expected);
}

TEST_CASE("ComponentDebug.aStepEndsWithTheCallOfACallback", "[debug]")
{
    // The next call has a stack made anew in the same place, which the step must not take for its own.
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto const kind = GENERATE(ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut);
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "called-back");
    program.guest.resumes = answers(100, kind);
    auto pending = program.call("called-back");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 3);
    REQUIRE_FALSE(program.guest.events.empty());
    CHECK((program.guest.events.size() == 1) == (kind == ResumeKind::StepOut));
    CHECK(std::ranges::all_of(program.guest.events,
                              [](std::string const& event) { return event.ends_with(" called-back"); }));
}

TEST_CASE("ComponentDebug.aThreadKeepsItsIdAndNoOtherGetsIt", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "callee");
    auto stopped = std::vector<GuestThreadId> {};
    program.guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
        auto const threads = program.store->threads();
        CHECK(std::ranges::count(threads, GuestThreadState::Running, &GuestThread::state) == 1);
        auto const running = std::ranges::find(threads, GuestThreadState::Running, &GuestThread::state);
        REQUIRE(running != threads.end());
        stopped.push_back(running->id);
        return std::nullopt;
    };
    auto const finish = [&](std::string_view name) {
        auto pending = program.call(name);
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
    };

    SECTION("threads that take turns, and those of a later call")
    {
        finish("threads");
        REQUIRE(stopped.size() == 4);
        CHECK(stopped[0] == stopped[2]);
        CHECK(stopped[1] == stopped[3]);
        CHECK(stopped[0] < stopped[1]);
        finish("steps");
        REQUIRE(stopped.size() == 6);
        CHECK(stopped[1] < stopped[4]);
    }
    SECTION("a function lifted with a callback, whose stack is another at each call")
    {
        finish("called-back");
        CHECK(program.guest.events == Events { "Breakpoint callee called-back", "Breakpoint callee back" });
        REQUIRE(stopped.size() == 2);
        CHECK(stopped[0] == stopped[1]);
    }
}

TEST_CASE("ComponentDebug.aThreadIsListedWithItsFunctionAndWhatItWaitsFor", "[debug]")
{
    struct Row
    {
        std::string_view text;
        std::string_view name;
        Events threads; ///< Each thread's function, what it waits for, and whether it has a stack.
    };
    // Between two turns, or once nothing moves any more.
    auto const row = GENERATE(
        Row { .text = Guest, .name = "yields", .threads = { "yields: its turn" } },
        Row { .text = Guest, .name = "sleeps", .threads = { "sleeps: another thread to resume it" } },
        // One a thread made belongs to that one's call.
        Row { .text = Guest,
              .name = "spins-beside",
              .threads = { "spins-beside: another thread to resume it", "spins-beside: its turn" } },
        // One that was made as the component was instantiated belongs to no export's call.
        Row { .text = StartingGuest,
              .name = "yields",
              .threads = { ": another thread to resume it", "yields: its turn" } },
        // Between two calls of the callback.
        Row { .text = Guest, .name = "called-back", .threads = { "called-back: its turn, no stack" } },
        // Not `yields`, as the instance within has it.
        Row { .text = NestingGuest, .name = "above-yields", .threads = { "above-yields: its turn" } },
        Row { .text = WaitingGuest,
              .name = "atomic",
              .threads = { "atomic: a notification", "atomic: its turn" } },
        Row { .text = PendingGuest, .name = "asks-sync", .threads = { "asks-sync: the end of a call" } },
        Row { .text = PendingGuest, .name = "reads-sync", .threads = { "reads-sync: an event" } },
        Row { .text = PendingGuest, .name = "waits-back", .threads = { "waits-back: an event, no stack" } },
        Row { .text = PendingGuest, .name = "waits", .threads = { "waits: an event" } });
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, row.text };
    auto const pending = program.call(row.name);
    REQUIRE(pending.has_value());
    REQUIRE(pending->state() == PendingState::Running);
    auto told = Events {};
    auto const threads = program.store->threads();
    for (auto const& thread: threads)
    {
        told.push_back(thread.function + ": "
                       + std::string { GuestWaitTable[static_cast<std::size_t>(thread.waitsFor)].text }
                       + (thread.stack ? "" : ", no stack"));
        CHECK(thread.index.has_value());
    }
    CHECK(told == row.threads);
    // Each of its own.
    for (auto const& thread: threads)
        CHECK((!thread.stack || std::ranges::count(threads, thread.stack, &GuestThread::stack) == 1));
}

TEST_CASE("ComponentDebug.aThreadThatMayNotEnterItsComponentSaysSo", "[debug]")
{
    // `sleeps` keeps the instance for itself: from a call that has not begun, and from a callback's next one.
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto const first = GENERATE("sleeps", "called-back");
    auto const second = std::string_view { first } == "sleeps" ? "yields" : "sleeps";
    auto program = Program { dispatch };
    auto const pending = program.call(first);
    REQUIRE(pending.has_value());
    auto const other = program.call(second);
    REQUIRE(other.has_value());
    auto const threads = program.store->threads();
    REQUIRE(threads.size() == 2);
    auto const kept =
        std::ranges::find_if(threads, [](GuestThread const& thread) { return thread.function != "sleeps"; });
    REQUIRE(kept != threads.end());
    CHECK(kept->state == GuestThreadState::Waiting);
    CHECK(kept->waitsFor == GuestWait::Entry);
    CHECK_FALSE(kept->stack.has_value());
    CHECK(program.guest.debugger.suspended().size() == 1);
}

TEST_CASE("ComponentDebug.aSuspendedStackEndsAsTheGuestGoesOn", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, WaitingGuest };
    auto kept = std::vector<debug::SuspendedStack> {};
    auto const checkGood = [&] {
        REQUIRE(kept.size() == 1);
        CHECK(kept[0].store() != nullptr);
        CHECK(kept[0].locals(1).has_value());
    };
    /// Nothing is read through it any more, and what it knew itself stays.
    auto const checkEnded = [&] {
        using debug::DebugError;
        REQUIRE(kept.size() == 1);
        REQUIRE(kept[0].frames().size() == 3);
        CHECK(kept[0].locals(1).error_or(DebugError::NotOffered) == DebugError::Expired);
        CHECK(kept[0].operands(1).error_or(DebugError::NotOffered) == DebugError::Expired);
        CHECK(kept[0].bodyOf(1).error_or(DebugError::NotOffered) == DebugError::Expired);
        // Before a frame is looked for.
        CHECK(kept[0].locals(9).error_or(DebugError::NotOffered) == DebugError::Expired);
        CHECK(kept[0].store() == nullptr);
        CHECK(kept[0].moduleOf(kept[0].frames()[1]) == nullptr);
    };

    SECTION("one of a stop, which the handler's own calls leave good")
    {
        program.guest.breakAt(program.component, "beside");
        program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            // The function called below starts a thread that stops here, too.
            if (!kept.empty())
                return std::nullopt;
            kept = paused.suspended();
            auto const& module = *paused.moduleOf(paused.frames().front());
            auto const index = DebuggedComponent::functionNamed(module, "begin");
            auto const function = paused.function(paused.frames().front().instance, index);
            REQUIRE(function.has_value());
            CHECK(paused.call(*function, {}, {}, { .steps = 100 }).has_value());
            checkGood();
            return std::nullopt;
        };
        auto const pending = program.call("nests");
        REQUIRE(pending.has_value());
        REQUIRE(program.store->tick().has_value());
        REQUIRE_FALSE(kept.empty());
        checkEnded();
    }
    SECTION("one between two turns")
    {
        auto const pending = program.call("nests");
        REQUIRE(pending.has_value());
        kept = program.guest.debugger.suspended();
        checkGood();
        // The other thread's, and the debugger hears of nothing else in it.
        REQUIRE(program.store->tick().has_value());
        CHECK(pending->state() == PendingState::Running);
        checkEnded();
    }
    // Nor once its thread ended, whose invocations are gone, in a store that lives on.
    CHECK_FALSE(program.drive().has_value());
    CHECK(program.store->threads().empty());
    checkEnded();
    // Nor once the store is gone.
    program.instance.reset();
    program.store.reset();
    checkEnded();
}

TEST_CASE("ComponentDebug.aReaderOfContextSlotsIsNotCalledWhereNoThreadRuns", "[debug]")
{
    // A typed call of an instance that reads no thread runs under none, so at a stop there the other
    // component's `context.get` has no slots to read. The guest goes on as if nobody had asked.
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, R"((component
      (component $reader
        (core func $get (canon context.get i32 0))
        (core module $n
          (import "" "get" (func $get (result i32)))
          (func $reads (export "reads") (result i32) (call $get)))
        (core instance $i (instantiate $n (with "" (instance (export "get" (func $get))))))
        (func (export "reads") (result u32) (canon lift (core func $i "reads"))))
      (instance (instantiate $reader))
      (core module $m (func $plain (export "plain") (result i32) (i32.const 5)))
      (core instance $i (instantiate $m))
      (func (export "plain") (result u32) (canon lift (core func $i "plain")))))" };
    program.guest.breakAt(program.component, "plain");
    auto refusals = std::vector<debug::CallRefusal> {};
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        CHECK(isoline::api::testing::runtimeOf(paused.store()).contextSlots() == nullptr);
        auto const stopped = paused.frames().front().instance;
        for (auto const at: { 1U - stopped, stopped })
        {
            // Each instance's last function: `reads` after its import, and `plain`.
            auto const function = paused.function(at, at == stopped ? 0 : 1);
            REQUIRE(function.has_value());
            auto results = std::array<isoline::api::Value, 1> {};
            auto const called = paused.call(*function, {}, results, { .steps = 200 });
            refusals.push_back(called ? debug::CallRefusal::None : called.error().refusal);
        }
        return std::nullopt;
    };
    program.start();
    auto plain = typed::TypedFunction<uint32_t()>::bind(*program.instance, "plain");
    REQUIRE(plain.has_value());
    CHECK((*plain)() == 5U);
    CHECK(refusals == std::vector { debug::CallRefusal::NoThread, debug::CallRefusal::None });
}

TEST_CASE("ComponentDebug.aStackOfAThreadThatAFailedCallMadeEndsWithTheCall", "[debug]")
{
    // The host, called by the handler's call, lists the thread which that call made and which ends as it
    // fails.
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, PendingGuest };
    program.guest.breakAt(program.component, "callee");
    auto const* stopped = static_cast<debug::PausedGuest const*>(nullptr);
    auto kept = std::vector<debug::SuspendedStack> {};
    auto wasGood = false;
    program.onGet = [&] {
        kept = stopped->suspended();
        wasGood = kept.size() == 1 && kept[0].locals(1).has_value();
    };
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        stopped = &paused;
        auto const& module = *paused.moduleOf(paused.frames().front());
        auto const call = callAtStop(paused, DebuggedComponent::functionNamed(module, "keeps-then-gets"));
        CHECK((call.error && call.error->refusal == debug::CallRefusal::WouldWait));
        REQUIRE(kept.size() == 1);
        CHECK(kept[0].locals(1).error_or(debug::DebugError::NotOffered) == debug::DebugError::Expired);
        CHECK(kept[0].store() == nullptr);
        // Those that wait on are listed anew.
        CHECK(paused.suspended().empty());
        return std::nullopt;
    };
    auto pending = program.call("owns");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    CHECK(wasGood);
    CHECK(pending->state() == PendingState::Returned);
}

TEST_CASE("ComponentDebug.anotherThreadReadsTheStacksWhileTheLoopIsParked", "[debug][gc]")
{
    // As a session does it, whose thread asks while the store's waits between two turns.
    auto program = Program { isoline::api::availableDispatches().front(), {}, keepingGuest() };
    auto pending = program.call("keeps");
    REQUIRE(pending.has_value());
    auto threads = std::vector<GuestThread> {};
    auto stacks = std::vector<debug::SuspendedStack> {};
    auto field = std::optional<isoline::api::Value> {};
    std::thread { [&] {
        threads = program.store->threads();
        stacks = program.guest.debugger.suspended();
        if (stacks.size() != 1)
            return;
        auto& core = *stacks[0].store();
        auto const scope = isoline::api::RootScope { core };
        if (auto const operands = stacks[0].operands(1); operands && !operands->empty())
            field =
                core.structGet(std::get<isoline::api::Ref>(std::get<isoline::api::Value>(operands->at(0))), 0)
                    .value();
    } }.join();
    REQUIRE(stacks.size() == 1);
    REQUIRE(threads.size() == 2);
    CHECK(threads[0].stack == stacks[0].id());
    CHECK(field == isoline::api::Value { isoline::api::I32 { 42 } });
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 84);
}

TEST_CASE("ComponentDebug.aStackOfAnEarlierWaitIsNotTakenForOneOfALater", "[debug]")
{
    // The thread waits at the same instruction at each turn, with other values, and no invocation begins.
    auto program = Program { isoline::api::availableDispatches().front(), {}, HandingGuest };
    auto const pending = program.call("hands");
    REQUIRE(pending.has_value());
    REQUIRE(program.store->tick().has_value());
    auto const earlier = program.guest.debugger.suspended();
    REQUIRE(earlier.size() == 2);
    REQUIRE(program.store->tick().has_value());
    REQUIRE(program.store->tick().has_value());
    auto const later = program.guest.debugger.suspended();
    REQUIRE(later.size() == 2);
    CHECK(std::ranges::equal(earlier[0].frames(), later[0].frames()));
    CHECK(earlier[0].locals(1).error_or(debug::DebugError::NotOffered) == debug::DebugError::Expired);
    auto const scope = isoline::api::RootScope { *later[0].store() };
    CHECK(later[0].locals(1).has_value());
}

TEST_CASE("ComponentDebug.aThreadThatWaitsForAnotherIsListedAsWaiting", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto states = States {};
    auto host = std::vector<bool> {};
    auto const look = [&](ComponentStore const& store) {
        for (auto const& thread: store.threads())
        {
            states.push_back(thread.state);
            host.push_back(thread.id == HostStackThread);
        }
    };

    SECTION("for the end of a call that runs on a thread of its own")
    {
        auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
        program.guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
            look(*program.store);
            auto const threads = program.store->threads();
            CHECK(threads.front().waitsFor == GuestWait::Call);
            CHECK(threads.front().function == "calls-apart");
            CHECK(threads.back().waitsFor == GuestWait::Nothing);
            CHECK(threads.back().function == "bad-apart");
            return std::nullopt;
        };
        auto const pending = program.call("calls-apart");
        CHECK((!pending || program.drive().has_value()));
        CHECK(states == States { GuestThreadState::Waiting, GuestThreadState::Running });
        CHECK(host == std::vector<bool> { false, false });
    }
    SECTION("the host's stack, below a host function that calls the guest")
    {
        auto program = Program { dispatch, {}, NestingGuest };
        program.guest.breakAt(program.component, "low");
        program.guest.breakAt(program.component, "high");
        program.guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
            look(*program.store);
            return std::nullopt;
        };
        program.onGet = [&] {
            std::ignore = program.call("above-yields");
        };
        program.start();
        CHECK(testing::callWith(*program.instance, "asks-host").has_value());
        CHECK(program.guest.events == Events { "Breakpoint low asks-host", "Breakpoint high yields" });
        CHECK(states
              == States { GuestThreadState::Running, GuestThreadState::Waiting, GuestThreadState::Running });
        CHECK(host == std::vector<bool> { true, true, false });
        // Back in the host, nothing of the first call is left; the second had its yield.
        CHECK(program.threads() == States { GuestThreadState::Ready });
    }
}

TEST_CASE("ComponentDebug.aStackWithTwoCallsOfTheGuestIsListedOnce", "[debug]")
{
    // The host, called by the guest, calls the guest anew on its stack, whose host starts a thread.
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, NestingGuest };
    program.guest.breakAt(program.component, "high");
    auto calls = 0;
    program.onGet = [&] {
        if (++calls == 1)
            CHECK(testing::callWith(*program.instance, "asks-host").has_value());
        else
            std::ignore = program.call("above-yields");
    };
    auto stops = 0;
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        ++stops;
        auto const stacks = paused.suspended();
        REQUIRE(stacks.size() == 1);
        CHECK(stacks.front().id() != paused.stack());
        auto const isGuests = [](debug::FrameInfo const& frame) {
            return frame.kind != debug::FrameKind::Host;
        };
        CHECK(std::ranges::count_if(stacks.front().frames(), isGuests) == 2);
        return std::nullopt;
    };
    program.start();
    CHECK(testing::callWith(*program.instance, "asks-host").has_value());
    CHECK(calls == 2);
    CHECK(stops == 1);
}

TEST_CASE("ComponentDebug.theStackOfAWaitingThreadIsRead", "[debug]")
{
    /// A frame of the thread that waits: what it runs, the instruction it stands at, and its values.
    struct Told
    {
        std::string function;
        uint32_t instruction = 0;
        std::vector<isoline::api::Value> locals {};
        std::vector<isoline::api::Value> operands {};
    };
    struct Row
    {
        std::string_view name;
        std::vector<Told> frames;
        uint32_t result;
    };
    using isoline::api::F64;
    using isoline::api::I32;
    using isoline::api::I64;
    auto const row = GENERATE(
        Row { .name = "nests",
              .frames = { { .function = "host" },
                          { .function = "inner",
                            .instruction = 4,
                            .locals = { I32 { 11 }, I64 { 9 } },
                            .operands = { I32 { 21 }, F64 { std::bit_cast<uint64_t>(2.5) } } },
                          { .function = "nests", .instruction = 3, .operands = { I32 { 3 } } } },
              .result = 24 },
        Row { .name = "tails",
              .frames = { { .function = "host" },
                          { .function = "tails", .instruction = 3, .operands = { I32 { 4 } } } },
              .result = 4 },
        Row { .name = "indirect",
              .frames = { { .function = "host" },
                          { .function = "indirect", .instruction = 3, .operands = { I32 { 6 } } } },
              .result = 6 },
        Row { .name = "by-ref",
              .frames = { { .function = "host" },
                          { .function = "by-ref", .instruction = 3, .operands = { I32 { 7 } } } },
              .result = 7 },
        Row { .name = "gone", .frames = { { .function = "host" } }, .result = 0 },
        // It waits in no host function, and stands at the wait itself, which took its three operands.
        Row { .name = "atomic",
              .frames = { { .function = "atomic", .instruction = 5, .operands = { I32 { 5 } } } },
              .result = 5 },
        Row { .name = "atomic64",
              .frames = { { .function = "atomic64", .instruction = 5, .operands = { I32 { 8 } } } },
              .result = 8 });
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, WaitingGuest };
    program.guest.breakAt(program.component, "beside");
    auto const same = [](std::expected<std::vector<debug::DebugValue>, debug::DebugError> const& read,
                         std::vector<isoline::api::Value> const& expected) {
        return read
               && std::ranges::equal(*read, expected, [](debug::DebugValue const& one, auto const& other) {
                      auto const* const value = std::get_if<isoline::api::Value>(&one);
                      return value != nullptr && *value == other;
                  });
    };
    auto const check = [&](std::vector<debug::SuspendedStack> const& stacks) {
        REQUIRE(stacks.size() == 1);
        auto const& stack = stacks.front();
        auto const threads = program.store->threads();
        REQUIRE(threads.size() == 2);
        CHECK(threads.front().stack == stack.id());
        REQUIRE(stack.frames().size() == row.frames.size());
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(row.frames.size())))
        {
            auto const& frame = stack.frames()[index];
            auto const& told = row.frames[index];
            if (told.function == "host")
            {
                CHECK(frame.kind == debug::FrameKind::Host);
                CHECK(stack.locals(index).error_or(debug::DebugError::Expired)
                      == debug::DebugError::NoSuchFrame);
                CHECK(stack.operands(index).error_or(debug::DebugError::Expired)
                      == debug::DebugError::NoSuchFrame);
                continue;
            }
            auto const& module = *stack.moduleOf(frame);
            CHECK(testing::functionName(module, frame.location.function) == told.function);
            auto const map = debug::CodeMap::of(module);
            REQUIRE(map.has_value());
            CHECK(frame.location == map->locationOf(frame.location.function, told.instruction).value());
            CHECK(stack.bodyOf(index).value() == map->bodyOf(frame.location.function).value());
            CHECK(same(stack.locals(index), told.locals));
            CHECK(same(stack.operands(index), told.operands));
        }
        CHECK_FALSE(stack.locals(static_cast<uint32_t>(row.frames.size())).has_value());
    };
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        CHECK(program.store->threads().back().stack == paused.stack());
        check(paused.suspended());
        return std::nullopt;
    };
    CHECK(program.guest.debugger.suspended().empty());
    auto pending = program.call(row.name);
    REQUIRE(pending.has_value());
    // Between two turns, before the other thread began.
    check(program.guest.debugger.suspended());
    CHECK_FALSE(program.drive().has_value());
    CHECK(program.guest.debugger.suspended().empty());
    REQUIRE(pending->state() == PendingState::Returned);
    CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == row.result);
    CHECK(program.guest.events == Events { "Breakpoint beside" });
}

TEST_CASE("ComponentDebug.objectsAndExceptionsOfAWaitingThreadAreRead", "[debug][gc]")
{
    // The stack: the yield's host frame, then `keeps`.
    constexpr auto Keeps = uint32_t { 1 };
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, {}, keepingGuest() };
    program.guest.breakAt(program.component, "beside");
    auto earlier = std::optional<debug::BorrowedException> {};
    /// Interrupts the store and collects, which pauses the collection.
    auto const pauseCollection = [](isoline::api::Store& core) {
        auto& store = isoline::api::testing::runtimeOf(core);
        store.interrupter()->interrupt();
        CHECK_FALSE(store.collect(garbagecollection::CollectionCause::HostRequest).has_value());
        REQUIRE(store.isCollectionPaused());
    };
    auto const isPaused = [](isoline::api::Store& core) {
        return isoline::api::testing::runtimeOf(core).isCollectionPaused();
    };

    SECTION("at a stop, also where a collection is paused")
    {
        auto const pauses = GENERATE(false, true);
        // Whichever read is first finds the heap whole.
        auto const operandsFirst = GENERATE(false, true);
        program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            auto const stacks = paused.suspended();
            REQUIRE(stacks.size() == 1);
            if (pauses)
                pauseCollection(paused.store());
            if (operandsFirst)
                CHECK(boxed(paused, stacks[0].operands(Keeps).value().at(0)) == 42);
            auto const locals = stacks[0].locals(Keeps).value();
            CHECK_FALSE(isPaused(paused.store()));
            CHECK(boxed(paused, locals.at(0)) == 42);
            auto const thrown = paused.exception(std::get<debug::BorrowedException>(locals.at(1)));
            REQUIRE(thrown.has_value());
            CHECK(boxed(paused, thrown->payload.at(0)) == 42);
            CHECK(boxed(paused, stacks[0].operands(Keeps).value().at(0)) == 42);
            // One lent between two turns is not good here.
            CHECK((earlier
                   && paused.exception(*earlier).error_or(debug::DebugError::NotOffered)
                          == debug::DebugError::Expired));
            return std::nullopt;
        };
        auto pending = program.call("keeps");
        REQUIRE(pending.has_value());
        {
            auto const stacks = program.guest.debugger.suspended();
            REQUIRE(stacks.size() == 1);
            auto const scope = isoline::api::RootScope { *stacks[0].store() };
            earlier = std::get<debug::BorrowedException>(stacks[0].locals(Keeps).value().at(1));
        }
        auto const failure = program.drive();
        CHECK(program.guest.events == Events { "Breakpoint beside" });
        REQUIRE(failure.has_value() == pauses);
        if (pauses)
            CHECK(failure->failure == ComponentCallFailure::Interrupted);
        else
            CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 84);
    }
    SECTION("between two turns, before and after a collection, which does not pause there")
    {
        auto pending = program.call("keeps");
        REQUIRE(pending.has_value());
        auto const stacks = program.guest.debugger.suspended();
        REQUIRE(stacks.size() == 1);
        auto& core = *stacks[0].store();
        auto const boxIn = [&] {
            auto const scope = isoline::api::RootScope { core };
            auto const box = std::get<isoline::api::Ref>(
                std::get<isoline::api::Value>(stacks[0].locals(Keeps).value().at(0)));
            return core.structGet(box, 0).value();
        };
        CHECK(boxIn() == isoline::api::Value { isoline::api::I32 { 42 } });
        auto& store = isoline::api::testing::runtimeOf(core);
        auto const collections = store.completedCollections();
        CHECK(store.collect(garbagecollection::CollectionCause::HostRequest).has_value());
        CHECK(store.completedCollections() == collections + 1);
        CHECK(boxIn() == isoline::api::Value { isoline::api::I32 { 42 } });
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 84);
    }
}

TEST_CASE("ComponentDebug.stoppingAtEveryInstructionOfTwoThreadsChangesNothing", "[debug][gc]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    // Both halves of the heap: some 30 of the guest's arrays, of which it makes 176.
    constexpr auto Limits =
        isoline::api::StoreLimits { .maxSteps = testing::DebuggedSteps, .maxGcHeapBytes = 65'536 };
    /// Runs `hands` to its end.
    /// @return What it returned, and in how many turns of the store's loop.
    auto const run = [](Program& program) {
        auto pending = program.call("hands");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        return std::pair { pending->takeResults()->root(0).scalar<uint32_t>(), program.turns };
    };
    auto undebugged = Program { dispatch, {}, HandingGuest, Limits, isoline::api::DebugCode::Omitted };
    auto const expected = run(undebugged);
    // As a model of the two threads has it: what each hands the other is in it.
    CHECK(expected.first == 3'477'272'717);

    auto debugged = Program { dispatch, {}, HandingGuest, Limits };
    auto stops = std::map<GuestThreadId, std::size_t> {};
    auto isStepping = false;
    auto reads = std::size_t { 0 }; // of the thread that waits
    auto const readAll = [&](std::vector<debug::SuspendedStack> const& stacks) {
        for (auto const& stack: stacks)
        {
            ++reads;
            auto const scope = isoline::api::RootScope { *stack.store() };
            auto const count = static_cast<uint32_t>(stack.frames().size());
            for (auto const index: std::views::iota(uint32_t { 1 }, count))
            {
                CHECK(stack.locals(index).has_value());
                CHECK(stack.operands(index).has_value());
            }
        }
    };
    debugged.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        for (auto const& thread: debugged.store->threads())
            if (thread.state == GuestThreadState::Running)
                ++stops[thread.id];
        for (auto const index:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(paused.frames().size())))
        {
            CHECK(paused.locals(index).has_value());
            CHECK(paused.operands(index).has_value());
        }
        readAll(paused.suspended());
        if (isStepping)
            return Resume { .kind = ResumeKind::StepIn };
        // Whichever thread runs next answers it.
        debugged.guest.debugger.requestPause();
        return std::nullopt;
    };

    SECTION("by a pause at each")
    {
        debugged.guest.debugger.requestPause();
        CHECK(run(debugged) == expected);
        REQUIRE(stops.size() == 2);
        CHECK(
            std::ranges::all_of(stops | std::views::values, [](std::size_t count) { return count > 1'000; }));
    }
    SECTION("nor does reading both threads between the turns")
    {
        debugged.betweenTurns = [&] {
            readAll(debugged.guest.debugger.suspended());
        };
        CHECK(run(debugged) == expected);
        CHECK(stops.empty());
        CHECK(reads > 16);
    }
    SECTION("by a step at each, which stays in its thread but for a breakpoint in the other")
    {
        isStepping = true;
        debugged.guest.breakAt(debugged.component, "takes-turns");
        CHECK(run(debugged) == expected);
        CHECK(stops.size() == 2);
        CHECK(reads > 0);
    }
}

TEST_CASE("ComponentDebug.aCallThatMayNotWaitStops", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "callee");
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        CHECK(program.threads() == States { GuestThreadState::Running });
        // Nor may a call wait there, where it would park the thread the host runs on.
        auto const waited = callAtStop(paused, SuspendFunction);
        CHECK(waited.error.has_value());
        return std::nullopt;
    };
    program.start();
    CHECK(testing::callWith(*program.instance, "plain").has_value());
    CHECK(program.guest.events == Events { "Breakpoint callee steps", "Breakpoint callee steps" });
}

TEST_CASE("ComponentDebug.aCallAtAStopLeavesNothingBehind", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    auto& guest = program.guest;
    auto call = std::optional<HandlerCall> {};
    /// Has the first stop call function @p index.
    auto const callAtFirst = [&](uint32_t index, std::vector<isoline::api::Value> arguments = {}) {
        guest.answer = [&, index, arguments = std::move(arguments)](
                           debug::PausedGuest& paused) -> std::optional<Resume> {
            if (!call)
                call = callAtStop(paused, index, arguments);
            CHECK(program.store->trapMessage().empty());
            CHECK_FALSE(program.store->isLockedDown());
            return std::nullopt;
        };
    };
    guest.breakAt(program.component, "callee");

    SECTION("one that would wait is refused, and its steps are lent to nobody")
    {
        callAtFirst(SuspendFunction);
        auto pending = program.call("lends");
        REQUIRE(pending.has_value());
        // In one entry, whose steps the lent ones were: the stop, then the other thread's 2,000 calls.
        CHECK(program.store->runUntil(*pending) == RunOutcome::Done);
        CHECK_FALSE(program.drive().has_value());
        REQUIRE((call && call->error));
        CHECK(call->error->refusal == debug::CallRefusal::WouldWait);
    }
    SECTION("one that yields goes on at once")
    {
        callAtFirst(YieldFunction);
        auto pending = program.call("steps");
        REQUIRE(pending.has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK((call && call->hasEnded));
    }
    SECTION("one whose callee has a thread of its own runs that")
    {
        callAtFirst(TurnsFunction);
        auto pending = program.call("steps");
        REQUIRE(pending.has_value());
        CHECK(pending->state() == PendingState::Returned);
        REQUIRE((call && call->hasEnded));
        CHECK(std::get<isoline::api::I32>(call->results.front()).bits == 9);
    }
    SECTION("one whose callee has a thread runs that beside one of the guest that waits")
    {
        callAtFirst(TurnsFunction);
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        REQUIRE((call && call->hasEnded));
        CHECK(std::get<isoline::api::I32>(call->results.front()).bits == 9);
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
    }
    SECTION("one that would let a thread of the guest run is refused")
    {
        guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            auto const& module = *paused.moduleOf(paused.frames().front());
            call = callAtStop(paused, DebuggedComponent::functionNamed(module, "switches"));
            return std::nullopt;
        };
        auto pending = program.call("parks");
        REQUIRE(pending.has_value());
        CHECK(pending->state() == PendingState::Returned);
        REQUIRE((call && call->error));
        CHECK(call->error->refusal == debug::CallRefusal::WouldWait);
        // The thread that it names did not run: it would have stopped in callee.
        CHECK(guest.events == Events { "Breakpoint callee parks" });
    }
    SECTION("one that a trap of the component model ends takes that trap with it")
    {
        callAtFirst(DropFunction, { isoline::api::I32 { .bits = 77 } });
        // The next call at the same stop finds nothing of it.
        guest.answer = [&, first = guest.answer](debug::PausedGuest& paused) -> std::optional<Resume> {
            auto const resume = first(paused);
            CHECK(callAtStop(paused, TurnsFunction).hasEnded);
            return resume;
        };
        auto pending = program.call("steps");
        REQUIRE(pending.has_value());
        CHECK(pending->state() == PendingState::Returned);
        REQUIRE((call && call->error));
        CHECK(call->error->refusal == debug::CallRefusal::None);
        CHECK(call->error->detail
              == isoline::api::CallError::Detail { isoline::api::Trap { isoline::api::TrapCode::HostTrap } });
    }
    SECTION("one whose callee in another instance traps does not lock the store down")
    {
        auto const index = GENERATE(BadFunction, BadApartFunction, StuckFunction, LateFunction);
        callAtFirst(index);
        // Nor is it worse for that instance, which the guest calls itself afterwards: a thread left behind
        // would keep it out.
        auto pending = program.call("calls-others");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(program.threads().empty());
        REQUIRE((call && call->error));
        CHECK(call->error->refusal
              == (index == StuckFunction ? debug::CallRefusal::WouldWait : debug::CallRefusal::None));
    }
    SECTION("one from another thread is refused")
    {
        guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            std::thread { [&] { call = callAtStop(paused, YieldFunction); } }.join();
            return std::nullopt;
        };
        auto pending = program.call("steps");
        REQUIRE(pending.has_value());
        CHECK(pending->state() == PendingState::Returned);
        REQUIRE((call && call->error));
        CHECK(call->error->refusal == debug::CallRefusal::OtherThread);
    }
}

TEST_CASE("ComponentDebug.whatARefusedCallBeganDoesNotReachTheGuest", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes }, PendingGuest };
    program.guest.breakAt(program.component, "callee");
    /// Has the stop call function @p name, which is refused.
    auto const callAtStopOf = [&](std::string_view name) {
        program.guest.answer = [&, name](debug::PausedGuest& paused) -> std::optional<Resume> {
            auto const& module = *paused.moduleOf(paused.frames().front());
            auto const call = callAtStop(paused, DebuggedComponent::functionNamed(module, name));
            CHECK((call.error && call.error->refusal == debug::CallRefusal::WouldWait));
            return std::nullopt;
        };
    };

    SECTION("a call of the host that ends afterwards")
    {
        callAtStopOf("asks");
        auto pending = program.call("hears");
        REQUIRE(pending.has_value());
        REQUIRE(pending->state() == PendingState::Running);
        REQUIRE(program.later->completions.size() == 1);
        auto isAsked = false;
        program.later->completions.front()->resolve(
            [&isAsked](canonical::ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
                isAsked = true;
                results.scalar(uint32_t { 42 });
                return {};
            });
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 7);
        CHECK_FALSE(isAsked);
        CHECK(program.guest.events == Events { "Breakpoint callee hears" });
    }
    SECTION("a stream, and a call of the host that it cancelled")
    {
        callAtStopOf(GENERATE("makes", "cancels"));
        auto pending = program.call("hears");
        REQUIRE(pending.has_value());
        CHECK(program.later->completions.size() == 1);
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 7);
        CHECK(program.guest.events == Events { "Breakpoint callee hears" });
    }
    SECTION("a call of the host that fails afterwards")
    {
        callAtStopOf("asks");
        auto pending = program.call("hears");
        REQUIRE(pending.has_value());
        REQUIRE(program.later->completions.size() == 1);
        program.later->completions.front()->fail(runtime::testing::embedderFailure());
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 7);
        CHECK_FALSE(program.store->isLockedDown());
    }
    SECTION("a read of a stream that another writes to afterwards")
    {
        callAtStopOf("reads");
        auto pending = program.call("streams");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 42);
        CHECK(program.guest.events == Events { "Breakpoint callee streams" });
    }
    SECTION("a copy through a future, either way")
    {
        callAtStopOf(GENERATE("reads-future", "writes-future"));
        auto pending = program.call("futures");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 42);
    }
    SECTION("a borrow, which would keep the guest from dropping what it owns")
    {
        callAtStopOf("keeps");
        auto pending = program.call("owns");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending->state() == PendingState::Returned);
        CHECK(pending->takeResults()->root(0).scalar<uint32_t>() == 42);
        CHECK(program.guest.events == Events { "Breakpoint callee owns" });
    }
}

TEST_CASE("ComponentDebug.aHostThatServesARefusedCallsReadIsAskedToFinish", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes }, PendingGuest };
    auto waker = std::optional<Waker> {};
    auto isReady = false;
    auto finishes = 0;
    /// Pending until the test has something: the byte 42 and three zeros. Asked to finish, as @p finished
    /// says.
    auto const answering = [&](Producer::Answer finished) {
        return [&, finished](Destination<uint8_t>& destination, Finish finish, Waker const& wakes) {
            waker = wakes;
            if (finish == Finish::Yes)
            {
                ++finishes;
                return finished;
            }
            if (!isReady)
                return Producer::Answer { Progress::Pending };
            auto const bytes = std::array<uint8_t, 4> { 42, 0, 0, 0 };
            CHECK(destination.write(std::span { bytes }).has_value());
            return Producer::Answer { Progress::Completed };
        };
    };
    /// Lets the producer have it, and the call end with what the guest read: none of it at the refused
    /// call's.
    auto const checkReadByGuest = [&](PendingCall& pending) {
        REQUIRE(pending.state() == PendingState::Running);
        REQUIRE(waker.has_value());
        isReady = true;
        waker->wake();
        CHECK_FALSE(program.drive().has_value());
        REQUIRE(pending.state() == PendingState::Returned);
        CHECK(pending.takeResults()->root(0).scalar<uint32_t>() == 42);
    };

    SECTION("a read it has not answered yet, whatever it says to that")
    {
        program.producer->body =
            answering(GENERATE(Producer::Answer { Progress::Pending },
                               Producer::Answer { Progress::Cancelled },
                               Producer::Answer { std::unexpect, runtime::testing::embedderFailure() }));
        program.guest.breakAt(program.component, "callee");
        program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            auto const& module = *paused.moduleOf(paused.frames().front());
            auto const call = callAtStop(paused, DebuggedComponent::functionNamed(module, "reads"));
            CHECK((call.error && call.error->refusal == debug::CallRefusal::WouldWait));
            return std::nullopt;
        };
        auto pending = program.call("served");
        REQUIRE(pending.has_value());
        CHECK(finishes == 1);
        checkReadByGuest(*pending);
        CHECK(program.guest.events == Events { "Breakpoint callee served" });
    }
    SECTION("a read whose host calls the guest at the same stop, which is refused as well")
    {
        auto* stopped = static_cast<debug::PausedGuest*>(nullptr);
        auto inner = 0;
        program.producer->body = [&, answer = answering(Progress::Pending)](
                                     Destination<uint8_t>& destination, Finish finish, Waker const& wakes) {
            if (auto* const paused = std::exchange(stopped, nullptr))
            {
                auto const& module = *paused->moduleOf(paused->frames().front());
                auto const call = callAtStop(*paused, DebuggedComponent::functionNamed(module, "asks"));
                inner += call.error.has_value() ? 1 : 0;
            }
            return answer(destination, finish, wakes);
        };
        program.guest.breakAt(program.component, "callee");
        program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            stopped = &paused;
            auto const& module = *paused.moduleOf(paused.frames().front());
            auto const call = callAtStop(paused, DebuggedComponent::functionNamed(module, "reads"));
            CHECK((call.error && call.error->refusal == debug::CallRefusal::WouldWait));
            return std::nullopt;
        };
        auto pending = program.call("served");
        REQUIRE(pending.has_value());
        CHECK(inner == 1);
        checkReadByGuest(*pending);
    }
    SECTION("but the guest's own read, which it serves as the call is refused, goes on")
    {
        auto refusals = 0;
        program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
            auto const& module = *paused.moduleOf(paused.frames().front());
            auto const call = callAtStop(paused, DebuggedComponent::functionNamed(module, "asks"));
            refusals += call.error && call.error->refusal == debug::CallRefusal::WouldWait ? 1 : 0;
            return std::nullopt;
        };
        // Asked first, the host calls the guest, which stops there.
        program.producer->body =
            [&, isFirst = true, answer = answering(Progress::Pending)](
                Destination<uint8_t>& destination, Finish finish, Waker const& wakes) mutable {
                if (std::exchange(isFirst, false))
                {
                    program.guest.debugger.requestPause();
                    CHECK(testing::callWith(*program.instance, "touch").has_value());
                }
                return answer(destination, finish, wakes);
            };
        auto pending = program.call("served");
        REQUIRE(pending.has_value());
        CHECK(refusals == 1);
        CHECK(finishes == 0);
        checkReadByGuest(*pending);
    }
}

TEST_CASE("ComponentDebug.aTrapSurvivesACallAtItsStop", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        auto const call = callAtStop(paused, DropFunction, { isoline::api::I32 { .bits = 78 } });
        CHECK(call.error.has_value());
        CHECK(program.store->trapMessage() == "unknown handle index 77");
        return std::nullopt;
    };
    auto const pending = program.call("drops");
    auto const failure = pending ? program.drive() : std::optional { pending.error() };
    REQUIRE(failure.has_value());
    CHECK(failure->message().contains("unknown handle index 77"));
    CHECK(program.guest.events == Events { "Trap drops" });
}

} // namespace isoline::component::api
