// SPDX-License-Identifier: Apache-2.0
#pragma once
// A guest of wasi:filesystem's descriptor streams (P14a Tasks 14–15), for the descriptor tests.

#include <cstdint>
#include <string_view>

namespace isoline::wasi::testing
{

/// What the guest's `future` export returns for `err(e)`: 1, and e's case index in the second byte.
[[nodiscard]] constexpr uint32_t fsFutureError(uint32_t caseIndex) noexcept
{
    return 1U | (caseIndex << 8U);
}

/// The guest. Its exports, each lifted async (stackful) and returning a u32 (0 where it has nothing to say):
/// `hold(d)` (keeps the descriptor d), `drop-descriptor`, `read-open(offset)` (the held descriptor's
/// read-via-stream, keeping the stream and future), `read(n)` (reads at most n bytes of it into address 0,
/// waiting; the read's payload), `drop-stream` (drops the stream it reads), `write-open(offset)` and
/// `append-open` (a stream passed to write-via-stream or append-via-stream, keeping the future), `poke(at,
/// byte)`, `write(n)` (writes the n bytes at 1024, waiting; the write's payload), `close` (drops the writable
/// end), `future` (reads the future kept last at 65200, waiting: 0 for ok, 1 | case << 8 for an error),
/// `byte(at)`; `dir-open` (read-directory of the held descriptor), `dir-read(n)` (reads at most n entries,
/// waiting; the read's payload), `dir-count(n)` (reads n-entry batches until the stream ends; how many it
/// read), `dir-most` (the most entries one read of dir-count took) and `dir-drop`.
inline constexpr auto FilesystemGuest = std::string_view { R"((component
  (type $s (stream u8))
  (type $ec (variant (case "access") (case "already") (case "bad-descriptor") (case "busy") (case "deadlock") (case "quota") (case "exist") (case "file-too-large") (case "illegal-byte-sequence") (case "in-progress") (case "interrupted") (case "invalid") (case "io") (case "is-directory") (case "loop") (case "too-many-links") (case "message-size") (case "name-too-long") (case "no-device") (case "no-entry") (case "no-lock") (case "insufficient-memory") (case "insufficient-space") (case "not-directory") (case "not-empty") (case "not-recoverable") (case "unsupported") (case "no-tty") (case "no-such-device") (case "overflow") (case "not-permitted") (case "pipe") (case "read-only") (case "invalid-seek") (case "text-file-busy") (case "cross-device") (case "other" (option string))))
  (type $r (result (error $ec)))
  (type $f (future $r))
  (type $dt (variant (case "block-device") (case "character-device") (case "directory") (case "fifo") (case "symbolic-link") (case "regular-file") (case "socket") (case "other" (option string))))
  (type $de (record (field "type" $dt) (field "name" string)))
  (type $ds (stream $de))
  (import "wasi:filesystem/types@0.3.3" (instance $types
    (export "descriptor" (type $d (sub resource)))
    (export "error-code" (type $e (eq $ec)))
    (type $fe (future (result (error $e))))
    (export "descriptor-type" (type $t (eq $dt)))
    (type $den (record (field "type" $t) (field "name" string)))
    (export "directory-entry" (type $en (eq $den)))
    (export "[method]descriptor.read-directory"
      (func (param "self" (borrow $d)) (result (tuple (stream $en) $fe))))
    (export "[method]descriptor.read-via-stream"
      (func (param "self" (borrow $d)) (param "offset" u64) (result (tuple (stream u8) $fe))))
    (export "[method]descriptor.write-via-stream"
      (func (param "self" (borrow $d)) (param "data" (stream u8)) (param "offset" u64) (result $fe)))
    (export "[method]descriptor.append-via-stream"
      (func (param "self" (borrow $d)) (param "data" (stream u8)) (result $fe)))))
  (alias export $types "descriptor" (type $descriptor))
  (alias export $types "[method]descriptor.read-via-stream" (func $read-via-stream))
  (alias export $types "[method]descriptor.write-via-stream" (func $write-via-stream))
  (alias export $types "[method]descriptor.append-via-stream" (func $append-via-stream))
  (alias export $types "[method]descriptor.read-directory" (func $read-directory))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 32768))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (if (i32.gt_u (global.get $next) (i32.mul (memory.size) (i32.const 65536)))
        (then (drop (memory.grow
          (i32.add (i32.div_u (i32.sub (global.get $next) (i32.mul (memory.size) (i32.const 65536))) (i32.const 65536))
                   (i32.const 1))))))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $read-via-stream-l (canon lower (func $read-via-stream) (memory $mem)))
  (core func $write-via-stream-l (canon lower (func $write-via-stream)))
  (core func $append-via-stream-l (canon lower (func $append-via-stream)))
  (core func $read-directory-l (canon lower (func $read-directory) (memory $mem)))
  (core func $dir-read (canon stream.read $ds async (memory $mem) (realloc $realloc)))
  (core func $dir-drop (canon stream.drop-readable $ds))
  (core func $drop-descriptor (canon resource.drop $descriptor))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $fread (canon future.read $f async (memory $mem) (realloc $realloc)))
  (core func $return (canon task.return (result u32)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32)))
    (import "" "read-via-stream" (func $read-via-stream (param i32 i64 i32)))
    (import "" "write-via-stream" (func $write-via-stream (param i32 i32 i64) (result i32)))
    (import "" "append-via-stream" (func $append-via-stream (param i32 i32) (result i32)))
    (import "" "read-directory" (func $read-directory (param i32 i32)))
    (import "" "dir-read" (func $dir-read (param i32 i32 i32) (result i32)))
    (import "" "dir-drop" (func $dir-drop (param i32)))
    (import "" "drop-descriptor" (func $drop-descriptor (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (global $descriptor (mut i32) (i32.const 0))
    (global $in (mut i32) (i32.const 0))
    (global $out (mut i32) (i32.const 0))
    (global $future (mut i32) (i32.const 0))
    (global $dir (mut i32) (i32.const 0))
    (global $most (mut i32) (i32.const 0))
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 65000)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 65004)))
    (func $open-out (result i32)
      (local $pair i64)
      (local.set $pair (call $new))
      (global.set $out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (i32.wrap_i64 (local.get $pair)))
    (func $impl-dir-open
      (call $read-directory (global.get $descriptor) (i32.const 65100))
      (global.set $dir (i32.load (i32.const 65100)))
      (global.set $future (i32.load (i32.const 65104))))
    (func $impl-dir-count (param $n i32) (result i32)
      (local $payload i32) (local $count i32) (local $total i32)
      (block $done
        (loop $more
          (local.set $payload
            (call $await (global.get $dir) (call $dir-read (global.get $dir) (i32.const 0) (local.get $n))))
          (local.set $count (i32.shr_u (local.get $payload) (i32.const 4)))
          (local.set $total (i32.add (local.get $total) (local.get $count)))
          (if (i32.gt_u (local.get $count) (global.get $most)) (then (global.set $most (local.get $count))))
          (br_if $done (i32.ne (i32.and (local.get $payload) (i32.const 15)) (i32.const 0)))
          (br $more)))
      (local.get $total))
    (func $impl-dir-read (param $n i32) (result i32)
      (call $await (global.get $dir) (call $dir-read (global.get $dir) (i32.const 0) (local.get $n))))
    (func $impl-dir-most (result i32) (global.get $most))
    (func $impl-dir-drop (call $dir-drop (global.get $dir)))
    (func $impl-hold (param $d i32)
      (global.set $descriptor (local.get $d)))
    (func $impl-drop-descriptor
      (call $drop-descriptor (global.get $descriptor)))
    (func $impl-read-open (param $offset i64)
      (call $read-via-stream (global.get $descriptor) (local.get $offset) (i32.const 65100))
      (global.set $in (i32.load (i32.const 65100)))
      (global.set $future (i32.load (i32.const 65104))))
    (func $impl-read (param $n i32) (result i32)
      (call $await (global.get $in) (call $read (global.get $in) (i32.const 0) (local.get $n))))
    (func $impl-drop-stream
      (call $drop-readable (global.get $in)))
    (func $impl-write-open (param $offset i64)
      (global.set $future
        (call $write-via-stream (global.get $descriptor) (call $open-out) (local.get $offset))))
    (func $impl-append-open
      (global.set $future (call $append-via-stream (global.get $descriptor) (call $open-out))))
    (func $impl-poke (param $at i32) (param $byte i32)
      (i32.store8 (local.get $at) (local.get $byte)))
    (func $impl-write (param $n i32) (result i32)
      (call $await (global.get $out) (call $write (global.get $out) (i32.const 1024) (local.get $n))))
    (func $impl-close
      (call $drop-writable (global.get $out)))
    (func $impl-future (result i32)
      (drop (call $await (global.get $future) (call $fread (global.get $future) (i32.const 65200))))
      (i32.or (i32.load8_u (i32.const 65200)) (i32.shl (i32.load8_u (i32.const 65204)) (i32.const 8))))
    (func $impl-byte (param $at i32) (result i32)
      (i32.load8_u (local.get $at)))
    (func (export "dir-open") (call $impl-dir-open) (call $return (i32.const 0)))
    (func (export "dir-count") (param $n i32) (call $return (call $impl-dir-count (local.get $n))))
    (func (export "dir-read") (param $n i32) (call $return (call $impl-dir-read (local.get $n))))
    (func (export "dir-most") (call $return (call $impl-dir-most)))
    (func (export "dir-drop") (call $impl-dir-drop) (call $return (i32.const 0)))
    (func (export "hold") (param $d i32)
      (call $impl-hold (local.get $d)) (call $return (i32.const 0)))
    (func (export "drop-descriptor")
      (call $impl-drop-descriptor ) (call $return (i32.const 0)))
    (func (export "read-open") (param $offset i64)
      (call $impl-read-open (local.get $offset)) (call $return (i32.const 0)))
    (func (export "read") (param $n i32)
      (call $return (call $impl-read (local.get $n))))
    (func (export "drop-stream")
      (call $impl-drop-stream ) (call $return (i32.const 0)))
    (func (export "write-open") (param $offset i64)
      (call $impl-write-open (local.get $offset)) (call $return (i32.const 0)))
    (func (export "append-open")
      (call $impl-append-open ) (call $return (i32.const 0)))
    (func (export "poke") (param $at i32) (param $byte i32)
      (call $impl-poke (local.get $at) (local.get $byte)) (call $return (i32.const 0)))
    (func (export "write") (param $n i32)
      (call $return (call $impl-write (local.get $n))))
    (func (export "close")
      (call $impl-close ) (call $return (i32.const 0)))
    (func (export "future")
      (call $return (call $impl-future )))
    (func (export "byte") (param $at i32)
      (call $return (call $impl-byte (local.get $at)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "read-via-stream" (func $read-via-stream-l))
    (export "write-via-stream" (func $write-via-stream-l))
    (export "append-via-stream" (func $append-via-stream-l))
    (export "read-directory" (func $read-directory-l))
    (export "dir-read" (func $dir-read))
    (export "dir-drop" (func $dir-drop))
    (export "drop-descriptor" (func $drop-descriptor))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "write" (func $write))
    (export "drop-readable" (func $drop-readable))
    (export "drop-writable" (func $drop-writable))
    (export "fread" (func $fread))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func (export "dir-open") async (result u32) (canon lift (core func $i "dir-open") async))
  (func (export "dir-count") async (param "n" u32) (result u32) (canon lift (core func $i "dir-count") async))
  (func (export "dir-read") async (param "n" u32) (result u32) (canon lift (core func $i "dir-read") async))
  (func (export "dir-most") async (result u32) (canon lift (core func $i "dir-most") async))
  (func (export "dir-drop") async (result u32) (canon lift (core func $i "dir-drop") async))
  (func (export "hold") async (param "d" (own $descriptor)) (result u32) (canon lift (core func $i "hold") async))
  (func (export "drop-descriptor") async (result u32) (canon lift (core func $i "drop-descriptor") async))
  (func (export "read-open") async (param "offset" u64) (result u32) (canon lift (core func $i "read-open") async))
  (func (export "read") async (param "n" u32) (result u32) (canon lift (core func $i "read") async))
  (func (export "drop-stream") async (result u32) (canon lift (core func $i "drop-stream") async))
  (func (export "write-open") async (param "offset" u64) (result u32) (canon lift (core func $i "write-open") async))
  (func (export "append-open") async (result u32) (canon lift (core func $i "append-open") async))
  (func (export "poke") async (param "at" u32) (param "byte" u32) (result u32) (canon lift (core func $i "poke") async))
  (func (export "write") async (param "n" u32) (result u32) (canon lift (core func $i "write") async))
  (func (export "close") async (result u32) (canon lift (core func $i "close") async))
  (func (export "future") async (result u32) (canon lift (core func $i "future") async))
  (func (export "byte") async (param "at" u32) (result u32) (canon lift (core func $i "byte") async)))
)" };

} // namespace isoline::wasi::testing
