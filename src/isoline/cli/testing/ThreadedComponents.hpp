// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include <isoline/wasi/http/testing/HttpServiceGuest.hpp>

// Commands and a service whose component has threads of its own (`thread.new-indirect`), in the text format.
namespace isoline::cli::testing
{

/// A wasi:cli/command component. @p functions is the text of its core module's functions, which define
/// `$worker`, of one i32, and export `run`; they may call `$new`, `$index`, `$resume-later`, `$suspend`,
/// `$yield` and `$return` (task.return of the command's result), and use the global `$done`.
/// @param functions The functions.
/// @return The component's text.
[[nodiscard]] inline std::string threadedCommand(std::string_view functions)
{
    return std::format(R"((component
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (core type $start (func (param i32)))
  (alias core export $libc "t" (core table $t))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $index (canon thread.index))
  (core func $resume-later (canon thread.resume-later))
  (core func $suspend (canon thread.suspend))
  (core func $yield (canon thread.yield))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "index" (func $index (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "suspend" (func $suspend (result i32)))
    (import "" "yield" (func $yield (result i32)))
    (import "" "return" (func $return (param i32)))
    (global $done (mut i32) (i32.const 0))
    (elem (i32.const 0) func $worker)
    {})
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "new" (func $new))
    (export "index" (func $index))
    (export "resume-later" (func $resume-later))
    (export "suspend" (func $suspend))
    (export "yield" (func $yield))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))",
                       functions);
}

/// The first thread starts a second one and yields until that has recorded its work; the command succeeds if
/// it has.
inline constexpr auto RecordingThread = std::string_view { R"(
    (func $record (param $value i32) (global.set $done (local.get $value)))
    (func $worker (param $argument i32) (call $record (i32.add (local.get $argument) (i32.const 1))))
    (func $waits
      (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $done)))))
    (func (export "run")
      (call $resume-later (call $new (i32.const 0) (i32.const 41)))
      (call $waits)
      (call $return (i32.ne (global.get $done) (i32.const 42))))
)" };

/// Each thread suspends once and is resumed by the other.
inline constexpr auto SuspendingThreads = std::string_view { R"(
    (func $worker (param $first i32)
      (call $resume-later (local.get $first))
      (drop (call $suspend))
      (global.set $done (i32.const 1)))
    (func (export "run")
      (local $second i32)
      (local.set $second (call $new (i32.const 0) (call $index)))
      (call $resume-later (local.get $second))
      (drop (call $suspend))
      (call $resume-later (local.get $second))
      (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $done))))
      (call $return (i32.const 0)))
)" };

/// The command has its result while the second thread still has work, which is never done: the run ends with
/// the result. Were it done, the thread would trap.
inline constexpr auto ThreadCutShort = std::string_view { R"(
    (func $worker (param i32)
      (drop (call $yield))
      (drop (call $yield))
      (unreachable))
    (func (export "run")
      (call $resume-later (call $new (i32.const 0) (i32.const 0)))
      (call $return (i32.const 0)))
)" };

/// The second thread traps while the first waits for it.
inline constexpr auto TrappingThread = std::string_view { R"(
    (func $worker (param i32) (unreachable))
    (func (export "run")
      (call $resume-later (call $new (i32.const 0) (i32.const 0)))
      (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $done))))
      (call $return (i32.const 0)))
)" };

/// The core module and the exports of threadedService(), behind HttpServiceGuest's imports and built-ins.
inline constexpr auto ThreadedServiceBody = std::string_view { R"(
  (import "wasi:random/insecure@0.3.2" (instance $insecure
    (export "get-insecure-random-u64" (func (result u64)))))
  (alias export $insecure "get-insecure-random-u64" (func $insecure-u64))
  (core func $told (canon lower (func $insecure-u64)))
  (import "wasi:random/random@0.3.2" (instance $random
    (export "get-random-u64" (func (result u64)))))
  (alias export $random "get-random-u64" (func $random-u64))
  (core func $mark (canon lower (func $random-u64)))
  (core func $drop-request (canon resource.drop $request))
  (core module $shared (table (export "t") 1 funcref))
  (core instance $shared (instantiate $shared))
  (core type $start (func (param i32)))
  (alias core export $shared "t" (core table $t))
  (core func $new (canon thread.new-indirect $start (core table $shared "t")))
  (core func $index (canon thread.index))
  (core func $resume-later (canon thread.resume-later))
  (core func $suspend (canon thread.suspend))
  (core func $yield (canon thread.yield))
  (core func $switch-to (canon thread.suspend-then-resume))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "t" (table 1 funcref))
    (import "" "return" (func $return (param i32 i32 i32 i64 i32 i32 i32 i32)))
    (import "" "new-fields" (func $new-fields (result i32)))
    (import "" "wait-for" (func $wait-for (param i64)))
    (import "" "path" (func $path (param i32 i32)))
    (import "" "response-new" (func $response-new (param i32 i32 i32 i32 i32)))
    (import "" "s-new" (func $s-new (result i64)))
    (import "" "s-write" (func $s-write (param i32 i32 i32) (result i32)))
    (import "" "s-drop-w" (func $s-drop-w (param i32)))
    (import "" "tf-new" (func $tf-new (result i64)))
    (import "" "tf-write" (func $tf-write (param i32 i32) (result i32)))
    (import "" "tf-drop-w" (func $tf-drop-w (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (import "" "told" (func $told (result i64)))
    (import "" "mark" (func $mark (result i64)))
    (import "" "drop-request" (func $drop-request (param i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "index" (func $index (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "suspend" (func $suspend (result i32)))
    (import "" "yield" (func $yield (result i32)))
    (import "" "switch-to" (func $switch-to (param i32) (result i32)))
    (data (i32.const 1024) "partial")
    (elem (i32.const 0) func $worker)
    (global $which (mut i32) (i32.const 0))    ;; the path's letter
    (global $value (mut i32) (i32.const 0))    ;; the path's number
    (global $first (mut i32) (i32.const 0))    ;; the index of the thread `handle` runs on
    (global $done (mut i32) (i32.const 0))     ;; what the other threads recorded
    (global $sent (mut i32) (i32.const 0))     ;; 1 once the response is written, or as much as will be
    (global $requests (mut i32) (i32.const 0)) ;; the requests this instance was given
    (global $body-out (mut i32) (i32.const 0))
    (global $trailers-out (mut i32) (i32.const 0))
    (func $is (param $letter i32) (result i32) (i32.eq (global.get $which) (local.get $letter)))
    ;; A stream's or a future's copy, waited for while it is blocked.
    (func $await (param $end i32) (param $status i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1)) (then (return)))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 65000)))
      (call $join (local.get $end) (i32.const 0)))
    ;; Returns the response, whose body $send writes and $end ends.
    (func $head
      (local $pair i64) (local $body-in i32) (local $trailers-in i32)
      (local.set $pair (call $s-new))
      (local.set $body-in (i32.wrap_i64 (local.get $pair)))
      (global.set $body-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (local.set $pair (call $tf-new))
      (local.set $trailers-in (i32.wrap_i64 (local.get $pair)))
      (global.set $trailers-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $response-new (call $new-fields) (i32.const 1) (local.get $body-in) (local.get $trailers-in)
        (i32.const 64100))
      (call $return (i32.const 0) (i32.load (i32.const 64100)) (i32.const 0) (i64.const 0)
        (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0)))
    (func $send (param $at i32) (param $length i32)
      (call $await (global.get $body-out)
        (call $s-write (global.get $body-out) (local.get $at) (local.get $length))))
    (func $end
      (call $s-drop-w (global.get $body-out))
      ;; ok(none): every byte of the value is zero.
      (call $await (global.get $trailers-out) (call $tf-write (global.get $trailers-out) (i32.const 64400)))
      (call $tf-drop-w (global.get $trailers-out)))
    ;; Answers with the path's letter and $number, of two digits.
    (func $answer (param $number i32)
      (i32.store8 (i32.const 1100) (global.get $which))
      (i32.store8 (i32.const 1101) (i32.add (i32.const 48) (i32.div_u (local.get $number) (i32.const 10))))
      (i32.store8 (i32.const 1102) (i32.add (i32.const 48) (i32.rem_u (local.get $number) (i32.const 10))))
      (i32.store8 (i32.const 1103) (i32.const 10))
      (call $head)
      (call $send (i32.const 1100) (i32.const 4))
      (call $end)
      (global.set $sent (i32.const 1)))
    (func $until-sent (loop $again (drop (call $yield)) (br_if $again (i32.eqz (global.get $sent)))))
    (func $until-told (loop $again (drop (call $yield)) (br_if $again (i64.eqz (call $told)))))
    (func $begin (if (i64.eq (call $told) (i64.const 2)) (then (loop $spin (br $spin)))))
    (start $begin)
    (func $forever (loop $again (drop (call $suspend)) (br $again)))
    (func $start-one (call $resume-later (call $new (i32.const 0) (global.get $value))))
    ;; Every thread but the first.
    (func $worker (param $number i32)
      (local $turns i32)
      (if (call $is (i32.const 119)) ;; w
        (then
          (loop $again
            (drop (call $yield))
            (br_if $again (i32.lt_u (local.tee $turns (i32.add (local.get $turns) (i32.const 1))) (i32.const 20))))
          (call $wait-for (i64.const 1000000))
          (global.set $done (i32.add (local.get $number) (i32.const 1)))
          (call $resume-later (global.get $first))))
      (if (call $is (i32.const 114)) ;; r
        (then (global.set $done (i32.add (global.get $done) (i32.const 1)))))
      (if (i32.or (call $is (i32.const 112)) (i32.or (call $is (i32.const 104)) (call $is (i32.const 103)))) ;; p h g
        (then (call $forever)))
      (if (call $is (i32.const 121)) (then (loop $again (drop (call $yield)) (br $again)))) ;; y
      (if (call $is (i32.const 108)) (then (call $until-sent) (call $until-told) (loop $spin (br $spin)))) ;; l
      (if (call $is (i32.const 110)) (then (drop (call $yield)) (call $start-one))) ;; n
      (if (call $is (i32.const 102)) ;; f
        (then (call $until-sent) (call $until-told) (drop (call $mark))))
      (if (call $is (i32.const 98)) (then (loop $spin (br $spin)))) ;; b
      (if (call $is (i32.const 120)) ;; x
        (then (loop $again (drop (call $switch-to (global.get $first))) (br $again))))
      (if (call $is (i32.const 116)) (then unreachable)) ;; t
      (if (call $is (i32.const 97)) (then (call $until-sent) unreachable)) ;; a
      (if (call $is (i32.const 100)) (then (call $wait-for (i64.const -1))))) ;; d
    ;; The path's letter and number, from the option<string> at 64000: its case, the pointer and the length. The
    ;; request goes then, whose body would hold its connection as long as the store lives.
    (func $read-path (param $request i32)
      (local $at i32) (local $end i32)
      (call $path (local.get $request) (i32.const 64000))
      (call $drop-request (local.get $request))
      (local.set $at (i32.load (i32.const 64004)))
      (local.set $end (i32.add (local.get $at) (i32.load (i32.const 64008))))
      (global.set $which (i32.load8_u (i32.add (local.get $at) (i32.const 1))))
      (local.set $at (i32.add (local.get $at) (i32.const 2)))
      (block $read
        (loop $digit
          (br_if $read (i32.ge_u (local.get $at) (local.get $end)))
          (global.set $value (i32.add (i32.mul (global.get $value) (i32.const 10))
                                      (i32.sub (i32.load8_u (local.get $at)) (i32.const 48))))
          (local.set $at (i32.add (local.get $at) (i32.const 1)))
          (br $digit))))
    (func (export "handle") (param $request i32)
      (local $count i32) (local $other i32)
      (global.set $requests (i32.add (global.get $requests) (i32.const 1)))
      (global.set $first (call $index))
      (call $read-path (local.get $request))
      (if (call $is (i32.const 111)) (then (call $answer (global.get $requests)) (return))) ;; o
      (if (call $is (i32.const 107)) (then (call $until-told) (call $answer (i32.const 0)) (return))) ;; k
      (if (call $is (i32.const 119)) ;; w
        (then (call $start-one) (drop (call $suspend)) (call $answer (global.get $done)) (return)))
      (if (call $is (i32.const 99)) ;; c
        (then
          (loop $more
            (drop (call $new (i32.const 0) (i32.const 0)))
            (br_if $more (i32.lt_u (local.tee $count (i32.add (local.get $count) (i32.const 1)))
                                   (global.get $value))))
          (call $answer (local.get $count))
          (return)))
      (if (call $is (i32.const 114)) ;; r
        (then
          (loop $more
            (call $start-one)
            (local.set $count (i32.add (local.get $count) (i32.const 1)))
            (loop $again (drop (call $yield)) (br_if $again (i32.lt_u (global.get $done) (local.get $count))))
            (br_if $more (i32.lt_u (local.get $count) (global.get $value))))
          (call $answer (local.get $count))
          (return)))
      (if (call $is (i32.const 120)) ;; x
        (then
          (local.set $other (call $new (i32.const 0) (i32.const 0)))
          (loop $again (drop (call $switch-to (local.get $other))) (br $again))))
      (call $start-one)
      (if (i32.or (i32.or (call $is (i32.const 98)) (call $is (i32.const 116))) ;; b t
                  (i32.or (call $is (i32.const 100)) (call $is (i32.const 103)))) ;; d g
        (then (call $forever)))
      (if (i32.or (call $is (i32.const 97)) (call $is (i32.const 104))) ;; a h
        (then
          (call $head)
          (call $send (i32.const 1024) (i32.const 7))
          (global.set $sent (i32.const 1))
          (call $forever)))
      (call $answer (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "t" (table $t))
    (export "return" (func $return))
    (export "new-fields" (func $new-fields-l))
    (export "wait-for" (func $wait-for-l))
    (export "path" (func $path-l))
    (export "response-new" (func $response-new-l))
    (export "s-new" (func $s-new))
    (export "s-write" (func $s-write))
    (export "s-drop-w" (func $s-drop-w))
    (export "tf-new" (func $tf-new))
    (export "tf-write" (func $tf-write))
    (export "tf-drop-w" (func $tf-drop-w))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))
    (export "told" (func $told))
    (export "mark" (func $mark))
    (export "drop-request" (func $drop-request))
    (export "new" (func $new))
    (export "index" (func $index))
    (export "resume-later" (func $resume-later))
    (export "suspend" (func $suspend))
    (export "yield" (func $yield))
    (export "switch-to" (func $switch-to))))))
  (func $handle async (param "request" (own $request)) (result $answer)
    (canon lift (core func $i "handle") async (memory $mem) (realloc $realloc)))
  (instance $handler (export "handle" (func $handle)))
  (export "wasi:http/handler@0.3.2" (instance $handler)))
)" };

/// What a test tells threadedService(), as the number wasi:random/insecure gives it.
enum class ServiceSignal : uint8_t
{
    Wait = 0, ///< `/k`, `/l` and `/f` wait.
    Go,       ///< They go on.
    GoAndSpin ///< They go on, and an instance made from now on spins in its start function.
};

/// A wasi:http service whose `handle` starts threads, by the letter after the path's `/` and the number after
/// that. An answer is that letter and two digits. Before the response:
/// - `/o` starts none, and answers how many requests its instance was given;
/// - `/k` starts none, and answers 00 once it is told to go on (ServiceSignal);
/// - `/wN` waits for a thread that yields, waits on the clock and records N + 1, which it answers;
/// - `/cN` starts N threads that never run, and answers N;
/// - `/rN` starts N threads, each once the one before it ended, and answers N;
/// - `/b` waits for a thread that spins, `/x` switches to and fro with one for ever;
/// - `/t` waits for a thread that traps, `/d` for one that waits on the clock for ever, `/g` for one that is
///   suspended for ever, as it is itself.
///
/// After it, whose answer is 00:
/// - `/p` leaves a thread suspended for ever, `/y` one that yields for ever, `/l` one that spins once it
///   is told to go on, `/n` one that starts the next and ends, for ever;
/// - `/f` leaves one that calls wasi:random/random, which nothing else does, once it is told to go on.
///
/// With a body of `partial` that does not end:
/// - `/a` leaves a thread that traps once that is written, `/h` one suspended for ever.
/// @return The component's text.
[[nodiscard]] inline std::string threadedService()
{
    // The imports, the libc and the built-ins, up to the core module.
    auto const guest = wasi::http::testing::HttpServiceGuest;
    return std::string { guest.substr(0, guest.find("(core module $m")) }.append(ThreadedServiceBody);
}

} // namespace isoline::cli::testing
