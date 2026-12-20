// SPDX-License-Identifier: Apache-2.0
#pragma once
// A guest of the WASI 0.2.9 interfaces wasip3 toolchains still link (D13's exception), for the compat layer's
// tests: what Rust's standard library reaches through them, and the blocking calls that suspend its thread.

#include <cstdint>
#include <string_view>

namespace isoline::wasi::testing
{

/// What the guest's exports return for an `err(stream-error)`: this bit, and the error's case index (0
/// last-operation-failed, 1 closed).
inline constexpr uint32_t StreamFailed = 0x8000'0000U;

/// The guest. Its exports, each lifted async (stackful) so that a blocking call suspends its thread rather
/// than the store, and each returning a u32: `poke(at, byte)`; `write-out(n)` (writes the n bytes at 1024 to
/// stdout's output-stream: 0, or StreamFailed | case); `check-out` (check-write's permit, or StreamFailed |
/// case); `flush-out` (blocking-flush: 0, or StreamFailed | case); `out-ready` (whether a pollable of the
/// output-stream is ready); `sleep(ns)` (blocks on subscribe-duration's pollable, then 0); `poll-two(ns)`
/// (polls a pollable due now and one due in ns: the ready list's length << 8 | its first index); `read-in(n)`
/// (blocking-read of at most n bytes of stdin's input-stream: their count, or StreamFailed | case);
/// `byte-read(i)` (byte i of the last read); `exit-err` (exit with err).
inline constexpr auto Wasi029Guest = std::string_view { R"((component
  (import "wasi:io/error@0.2.9" (instance $error-i
    (export "error" (type (sub resource)))))
  (alias export $error-i "error" (type $error))
  (import "wasi:io/poll@0.2.9" (instance $poll-i
    (export "pollable" (type $p (sub resource)))
    (export "[method]pollable.ready" (func (param "self" (borrow $p)) (result bool)))
    (export "[method]pollable.block" (func (param "self" (borrow $p))))
    (export "poll" (func (param "in" (list (borrow $p))) (result (list u32))))))
  (alias export $poll-i "pollable" (type $pollable))
  (import "wasi:io/streams@0.2.9" (instance $streams-i
    (export "error" (type $e (eq $error)))
    (export "pollable" (type $pp (eq $pollable)))
    (export "input-stream" (type $in (sub resource)))
    (export "output-stream" (type $out (sub resource)))
    (type $se (variant (case "last-operation-failed" (own $e)) (case "closed")))
    (export "stream-error" (type $sev (eq $se)))
    (export "[method]input-stream.blocking-read"
      (func (param "self" (borrow $in)) (param "len" u64) (result (result (list u8) (error $sev)))))
    (export "[method]output-stream.check-write"
      (func (param "self" (borrow $out)) (result (result u64 (error $sev)))))
    (export "[method]output-stream.write"
      (func (param "self" (borrow $out)) (param "contents" (list u8)) (result (result (error $sev)))))
    (export "[method]output-stream.blocking-flush"
      (func (param "self" (borrow $out)) (result (result (error $sev)))))
    (export "[method]output-stream.subscribe" (func (param "self" (borrow $out)) (result (own $pp))))))
  (alias export $streams-i "input-stream" (type $input-stream))
  (alias export $streams-i "output-stream" (type $output-stream))
  (import "wasi:clocks/monotonic-clock@0.2.9" (instance $clock-i
    (export "pollable" (type $pp (eq $pollable)))
    (export "subscribe-duration" (func (param "when" u64) (result (own $pp))))))
  (import "wasi:cli/stdout@0.2.9" (instance $stdout-i
    (export "output-stream" (type $o (eq $output-stream)))
    (export "get-stdout" (func (result (own $o))))))
  (import "wasi:cli/stdin@0.2.9" (instance $stdin-i
    (export "input-stream" (type $i (eq $input-stream)))
    (export "get-stdin" (func (result (own $i))))))
  (import "wasi:cli/exit@0.2.9" (instance $exit-i
    (export "exit" (func (param "status" (result))))))
  (alias export $poll-i "[method]pollable.ready" (func $ready-f))
  (alias export $poll-i "[method]pollable.block" (func $block-f))
  (alias export $poll-i "poll" (func $poll-f))
  (alias export $streams-i "[method]input-stream.blocking-read" (func $blocking-read-f))
  (alias export $streams-i "[method]output-stream.check-write" (func $check-write-f))
  (alias export $streams-i "[method]output-stream.write" (func $write-f))
  (alias export $streams-i "[method]output-stream.blocking-flush" (func $blocking-flush-f))
  (alias export $streams-i "[method]output-stream.subscribe" (func $subscribe-f))
  (alias export $clock-i "subscribe-duration" (func $subscribe-duration-f))
  (alias export $stdout-i "get-stdout" (func $get-stdout-f))
  (alias export $stdin-i "get-stdin" (func $get-stdin-f))
  (alias export $exit-i "exit" (func $exit-f))
  (core module $libc
    (memory (export "mem") 1)
    (global $heap (mut i32) (i32.const 32768))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $heap) (i32.sub (local.get 2) (i32.const 1)))
                              (i32.sub (i32.const 0) (local.get 2))))
      (global.set $heap (i32.add (local.get $at) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $ready (canon lower (func $ready-f)))
  (core func $block (canon lower (func $block-f)))
  (core func $poll (canon lower (func $poll-f) (memory $mem) (realloc $realloc)))
  (core func $blocking-read (canon lower (func $blocking-read-f) (memory $mem) (realloc $realloc)))
  (core func $check-write (canon lower (func $check-write-f) (memory $mem)))
  (core func $write (canon lower (func $write-f) (memory $mem)))
  (core func $blocking-flush (canon lower (func $blocking-flush-f) (memory $mem)))
  (core func $subscribe (canon lower (func $subscribe-f)))
  (core func $subscribe-duration (canon lower (func $subscribe-duration-f)))
  (core func $get-stdout (canon lower (func $get-stdout-f)))
  (core func $get-stdin (canon lower (func $get-stdin-f)))
  (core func $exit (canon lower (func $exit-f)))
  (core func $drop-pollable (canon resource.drop $pollable))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32)))
    (import "" "ready" (func $ready (param i32) (result i32)))
    (import "" "block" (func $block (param i32)))
    (import "" "poll" (func $poll (param i32 i32 i32)))
    (import "" "blocking-read" (func $blocking-read (param i32 i64 i32)))
    (import "" "check-write" (func $check-write (param i32 i32)))
    (import "" "write" (func $write (param i32 i32 i32 i32)))
    (import "" "blocking-flush" (func $blocking-flush (param i32 i32)))
    (import "" "subscribe" (func $subscribe (param i32) (result i32)))
    (import "" "subscribe-duration" (func $subscribe-duration (param i64) (result i32)))
    (import "" "get-stdout" (func $get-stdout (result i32)))
    (import "" "get-stdin" (func $get-stdin (result i32)))
    (import "" "exit" (func $exit (param i32)))
    (import "" "drop-pollable" (func $drop-pollable (param i32)))
    (global $out (mut i32) (i32.const 0))
    (global $in (mut i32) (i32.const 0))
    (global $read-at (mut i32) (i32.const 0))
    (func $stdout (result i32)
      (if (i32.eqz (global.get $out)) (then (global.set $out (call $get-stdout))))
      (global.get $out))
    (func $stdin (result i32)
      (if (i32.eqz (global.get $in)) (then (global.set $in (call $get-stdin))))
      (global.get $in))
    ;; A result<_, stream-error> at 200: 0, or StreamFailed | the error's case.
    (func $unit-result (result i32)
      (if (result i32) (i32.eqz (i32.load8_u (i32.const 200)))
        (then (i32.const 0))
        (else (i32.or (i32.const 0x80000000) (i32.load8_u (i32.const 204))))))
    (func $impl-poke (param $at i32) (param $byte i32) (result i32)
      (i32.store8 (local.get $at) (local.get $byte)) (i32.const 0))
    (func $impl-write-out (param $n i32) (result i32)
      (call $write (call $stdout) (i32.const 1024) (local.get $n) (i32.const 200))
      (call $unit-result))
    (func $impl-check-out (result i32)
      (call $check-write (call $stdout) (i32.const 200))
      (if (result i32) (i32.eqz (i32.load8_u (i32.const 200)))
        (then (i32.wrap_i64 (i64.load (i32.const 208))))
        (else (i32.or (i32.const 0x80000000) (i32.load8_u (i32.const 208))))))
    (func $impl-flush-out (result i32)
      (call $blocking-flush (call $stdout) (i32.const 200))
      (call $unit-result))
    (func $impl-out-ready (result i32)
      (local $p i32) (local $ready i32)
      (local.set $p (call $subscribe (call $stdout)))
      (local.set $ready (call $ready (local.get $p)))
      (call $drop-pollable (local.get $p))
      (local.get $ready))
    (func $impl-sleep (param $ns i32) (result i32)
      (local $p i32)
      (local.set $p (call $subscribe-duration (i64.extend_i32_u (local.get $ns))))
      (call $block (local.get $p))
      (call $drop-pollable (local.get $p))
      (i32.const 0))
    (func $impl-poll-two (param $ns i32) (result i32)
      (local $now i32) (local $later i32) (local $list i32)
      (local.set $now (call $subscribe-duration (i64.const 0)))
      (local.set $later (call $subscribe-duration (i64.extend_i32_u (local.get $ns))))
      (i32.store (i32.const 300) (local.get $later))
      (i32.store (i32.const 304) (local.get $now))
      (call $poll (i32.const 300) (i32.const 2) (i32.const 200))
      (call $drop-pollable (local.get $now))
      (call $drop-pollable (local.get $later))
      (local.set $list (i32.load (i32.const 200)))
      (i32.or (i32.shl (i32.load (i32.const 204)) (i32.const 8)) (i32.load (local.get $list))))
    (func $impl-read-in (param $n i32) (result i32)
      (call $blocking-read (call $stdin) (i64.extend_i32_u (local.get $n)) (i32.const 200))
      (if (result i32) (i32.eqz (i32.load8_u (i32.const 200)))
        (then (global.set $read-at (i32.load (i32.const 204))) (i32.load (i32.const 208)))
        (else (i32.or (i32.const 0x80000000) (i32.load8_u (i32.const 204))))))
    (func $impl-byte-read (param $i i32) (result i32)
      (i32.load8_u (i32.add (global.get $read-at) (local.get $i))))
    (func $impl-exit-err (result i32)
      (call $exit (i32.const 1)) (i32.const 0))
    (func (export "poke") (param i32 i32) (call $return (call $impl-poke (local.get 0) (local.get 1))))
    (func (export "write-out") (param i32) (call $return (call $impl-write-out (local.get 0))))
    (func (export "check-out") (call $return (call $impl-check-out)))
    (func (export "flush-out") (call $return (call $impl-flush-out)))
    (func (export "out-ready") (call $return (call $impl-out-ready)))
    (func (export "sleep") (param i32) (call $return (call $impl-sleep (local.get 0))))
    (func (export "poll-two") (param i32) (call $return (call $impl-poll-two (local.get 0))))
    (func (export "read-in") (param i32) (call $return (call $impl-read-in (local.get 0))))
    (func (export "byte-read") (param i32) (call $return (call $impl-byte-read (local.get 0))))
    (func (export "exit-err") (call $return (call $impl-exit-err))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "ready" (func $ready))
    (export "block" (func $block))
    (export "poll" (func $poll))
    (export "blocking-read" (func $blocking-read))
    (export "check-write" (func $check-write))
    (export "write" (func $write))
    (export "blocking-flush" (func $blocking-flush))
    (export "subscribe" (func $subscribe))
    (export "subscribe-duration" (func $subscribe-duration))
    (export "get-stdout" (func $get-stdout))
    (export "get-stdin" (func $get-stdin))
    (export "exit" (func $exit))
    (export "drop-pollable" (func $drop-pollable))))))
  (func (export "poke") async (param "at" u32) (param "byte" u32) (result u32) (canon lift (core func $i "poke") async))
  (func (export "write-out") async (param "n" u32) (result u32) (canon lift (core func $i "write-out") async))
  (func (export "check-out") async (result u32) (canon lift (core func $i "check-out") async))
  (func (export "flush-out") async (result u32) (canon lift (core func $i "flush-out") async))
  (func (export "out-ready") async (result u32) (canon lift (core func $i "out-ready") async))
  (func (export "sleep") async (param "ns" u32) (result u32) (canon lift (core func $i "sleep") async))
  (func (export "poll-two") async (param "ns" u32) (result u32) (canon lift (core func $i "poll-two") async))
  (func (export "read-in") async (param "n" u32) (result u32) (canon lift (core func $i "read-in") async))
  (func (export "byte-read") async (param "i" u32) (result u32) (canon lift (core func $i "byte-read") async))
  (func (export "exit-err") async (result u32) (canon lift (core func $i "exit-err") async)))
)" };

} // namespace isoline::wasi::testing
