// SPDX-License-Identifier: Apache-2.0
#pragma once
// A guest of wasi:cli's streams and exit (P14a Task 13), for the pump and CLI tests.

#include <cstdint>
#include <string_view>

namespace isoline::wasi::testing
{

/// The status of a stream or future copy in its payload's low four bits (the canonical ABI's).
enum class CopyStatus : uint8_t
{
    Completed = 0, ///< It completed.
    Dropped = 1,   ///< The other end dropped.
    Cancelled = 2, ///< It was cancelled.
};

/// The status of the copy payload @p payload.
[[nodiscard]] constexpr CopyStatus statusOf(uint32_t payload) noexcept
{
    return static_cast<CopyStatus>(payload & 0xFU);
}

/// The element count of the copy payload @p payload.
[[nodiscard]] constexpr uint32_t countOf(uint32_t payload) noexcept
{
    return payload >> 4U;
}

/// What a guest's `*-future` export returns for `ok`.
inline constexpr uint32_t FutureOk = 0;

/// What it returns for `err(e)`: 1, and e's case index in the second byte.
[[nodiscard]] constexpr uint32_t futureError(uint32_t caseIndex) noexcept
{
    return 1U | (caseIndex << 8U);
}

/// The guest. Its exports, each lifted async (stackful) so that a wait suspends it rather than the store, and
/// each returning a u32 (0 where it has nothing to say): `stdin-open` (read-via-stream, keeping the stream
/// and future), `stdin-read(n)` (reads at most n bytes of it into address 0, waiting, and returns the read's
/// payload), `stdin-drop` (drops the stream), `stdin-future` (reads its future at 65200, waiting: 0 for ok, 1
/// | case << 8 for an error), `stdin-drain(n)` (reads n-byte chunks until the stream ends, returning the
/// bytes read; their sum is `stdin-sum`'s), `stdout-open` (makes a stream and passes it to stdout's
/// write-via-stream, keeping the future), `poke(at, byte)`, `stdout-write(n)` (writes the n bytes at 1024,
/// waiting, and returns the write's payload), `stdout-close` (drops the writable end), `stdout-future` (as
/// stdin-future), `byte(at)`, `exit-ok`, `exit-err` and `exit-with(code)`.
inline constexpr auto CliGuest = std::string_view { R"((component
  (type $s (stream u8))
  (type $ec (enum "io" "illegal-byte-sequence" "pipe"))
  (type $r (result (error $ec)))
  (type $f (future $r))
  (import "wasi:cli/stdin@0.3.3" (instance $stdin
    (export "error-code" (type $e (eq $ec)))
    (type $fe (future (result (error $e))))
    (export "read-via-stream" (func (result (tuple (stream u8) $fe))))))
  (import "wasi:cli/stdout@0.3.3" (instance $stdout
    (export "error-code" (type $e (eq $ec)))
    (type $fe (future (result (error $e))))
    (export "write-via-stream" (func (param "data" (stream u8)) (result $fe)))))
  (import "wasi:cli/exit@0.3.3" (instance $exit
    (export "exit" (func (param "status" (result))))
    (export "exit-with-code" (func (param "status-code" u8)))))
  (alias export $stdin "read-via-stream" (func $read-via-stream))
  (alias export $stdout "write-via-stream" (func $write-via-stream))
  (alias export $exit "exit" (func $exit))
  (alias export $exit "exit-with-code" (func $exit-with-code))
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $read-via-stream-l (canon lower (func $read-via-stream) (memory $mem)))
  (core func $write-via-stream-l (canon lower (func $write-via-stream)))
  (core func $exit-l (canon lower (func $exit)))
  (core func $exit-with-code-l (canon lower (func $exit-with-code)))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $fread (canon future.read $f async (memory $mem)))
  (core func $return (canon task.return (result u32)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32)))
    (import "" "read-via-stream" (func $read-via-stream (param i32)))
    (import "" "write-via-stream" (func $write-via-stream (param i32) (result i32)))
    (import "" "exit" (func $exit (param i32)))
    (import "" "exit-with-code" (func $exit-with-code (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (global $in (mut i32) (i32.const 0))
    (global $in-future (mut i32) (i32.const 0))
    (global $out (mut i32) (i32.const 0))
    (global $out-future (mut i32) (i32.const 0))
    (global $sum (mut i32) (i32.const 0))
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 65000)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 65004)))
    (func $future (param $f i32) (result i32)
      (drop (call $await (local.get $f) (call $fread (local.get $f) (i32.const 65200))))
      (i32.load16_u (i32.const 65200)))
    (func $impl-stdin-open
      (call $read-via-stream (i32.const 65100))
      (global.set $in (i32.load (i32.const 65100)))
      (global.set $in-future (i32.load (i32.const 65104))))
    (func $impl-stdin-read (param $n i32) (result i32)
      (call $await (global.get $in) (call $read (global.get $in) (i32.const 0) (local.get $n))))
    (func $impl-stdin-drop
      (call $drop-readable (global.get $in)))
    (func $impl-stdin-future (result i32)
      (call $future (global.get $in-future)))
    (func $impl-stdin-drain (param $n i32) (result i32)
      (local $payload i32) (local $count i32) (local $total i32) (local $at i32)
      (block $done
        (loop $more
          (local.set $payload
            (call $await (global.get $in) (call $read (global.get $in) (i32.const 0) (local.get $n))))
          (local.set $count (i32.shr_u (local.get $payload) (i32.const 4)))
          (local.set $total (i32.add (local.get $total) (local.get $count)))
          (local.set $at (i32.const 0))
          (block $summed
            (loop $sum
              (br_if $summed (i32.ge_u (local.get $at) (local.get $count)))
              (global.set $sum (i32.add (global.get $sum) (i32.load8_u (local.get $at))))
              (local.set $at (i32.add (local.get $at) (i32.const 1)))
              (br $sum)))
          (br_if $done (i32.ne (i32.and (local.get $payload) (i32.const 15)) (i32.const 0)))
          (br $more)))
      (local.get $total))
    (func $impl-stdin-sum (result i32)
      (global.get $sum))
    (func $impl-stdout-open
      (local $pair i64)
      (local.set $pair (call $new))
      (global.set $out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (global.set $out-future (call $write-via-stream (i32.wrap_i64 (local.get $pair)))))
    (func $impl-poke (param $at i32) (param $byte i32)
      (i32.store8 (local.get $at) (local.get $byte)))
    (func $impl-stdout-write (param $n i32) (result i32)
      (call $await (global.get $out) (call $write (global.get $out) (i32.const 1024) (local.get $n))))
    (func $impl-stdout-close
      (call $drop-writable (global.get $out)))
    (func $impl-stdout-future (result i32)
      (call $future (global.get $out-future)))
    (func $impl-byte (param $at i32) (result i32)
      (i32.load8_u (local.get $at)))
    (func $impl-exit-ok (call $exit (i32.const 0)))
    (func $impl-exit-err (call $exit (i32.const 1)))
    (func $impl-exit-with (param $code i32) (call $exit-with-code (local.get $code)))
    (func (export "stdin-open")
      (call $impl-stdin-open ) (call $return (i32.const 0)))
    (func (export "stdin-read") (param $n i32)
      (call $return (call $impl-stdin-read (local.get $n))))
    (func (export "stdin-drop")
      (call $impl-stdin-drop ) (call $return (i32.const 0)))
    (func (export "stdin-future")
      (call $return (call $impl-stdin-future )))
    (func (export "stdin-drain") (param $n i32)
      (call $return (call $impl-stdin-drain (local.get $n))))
    (func (export "stdin-sum")
      (call $return (call $impl-stdin-sum )))
    (func (export "stdout-open")
      (call $impl-stdout-open ) (call $return (i32.const 0)))
    (func (export "poke") (param $at i32) (param $byte i32)
      (call $impl-poke (local.get $at) (local.get $byte)) (call $return (i32.const 0)))
    (func (export "stdout-write") (param $n i32)
      (call $return (call $impl-stdout-write (local.get $n))))
    (func (export "stdout-close")
      (call $impl-stdout-close ) (call $return (i32.const 0)))
    (func (export "stdout-future")
      (call $return (call $impl-stdout-future )))
    (func (export "byte") (param $at i32)
      (call $return (call $impl-byte (local.get $at))))
    (func (export "exit-ok")
      (call $impl-exit-ok ) (call $return (i32.const 0)))
    (func (export "exit-err")
      (call $impl-exit-err ) (call $return (i32.const 0)))
    (func (export "exit-with") (param $code i32)
      (call $impl-exit-with (local.get $code)) (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "read-via-stream" (func $read-via-stream-l))
    (export "write-via-stream" (func $write-via-stream-l))
    (export "exit" (func $exit-l))
    (export "exit-with-code" (func $exit-with-code-l))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "write" (func $write))
    (export "drop-readable" (func $drop-readable))
    (export "drop-writable" (func $drop-writable))
    (export "fread" (func $fread))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func (export "stdin-open") async (result u32) (canon lift (core func $i "stdin-open") async))
  (func (export "stdin-read") async (param "n" u32) (result u32) (canon lift (core func $i "stdin-read") async))
  (func (export "stdin-drop") async (result u32) (canon lift (core func $i "stdin-drop") async))
  (func (export "stdin-future") async (result u32) (canon lift (core func $i "stdin-future") async))
  (func (export "stdin-drain") async (param "n" u32) (result u32) (canon lift (core func $i "stdin-drain") async))
  (func (export "stdin-sum") async (result u32) (canon lift (core func $i "stdin-sum") async))
  (func (export "stdout-open") async (result u32) (canon lift (core func $i "stdout-open") async))
  (func (export "poke") async (param "at" u32) (param "byte" u32) (result u32) (canon lift (core func $i "poke") async))
  (func (export "stdout-write") async (param "n" u32) (result u32) (canon lift (core func $i "stdout-write") async))
  (func (export "stdout-close") async (result u32) (canon lift (core func $i "stdout-close") async))
  (func (export "stdout-future") async (result u32) (canon lift (core func $i "stdout-future") async))
  (func (export "byte") async (param "at" u32) (result u32) (canon lift (core func $i "byte") async))
  (func (export "exit-ok") async (result u32) (canon lift (core func $i "exit-ok") async))
  (func (export "exit-err") async (result u32) (canon lift (core func $i "exit-err") async))
  (func (export "exit-with") async (param "code" u32) (result u32) (canon lift (core func $i "exit-with") async)))
)" };

} // namespace isoline::wasi::testing
