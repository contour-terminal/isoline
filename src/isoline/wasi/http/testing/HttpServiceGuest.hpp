// SPDX-License-Identifier: Apache-2.0
#pragma once
// Guests of the wasi:http service and middleware worlds (P14b Task 14), for the cases the pinned suite's
// http-service guests cannot provoke: a trap before and after the response head, error-code results, and
// a middleware forwarding through its imported handler.

#include <string_view>

namespace isoline::wasi::http::testing
{

/// A service: its `handle` (lifted async, stackful) answers by the request's path, the byte after its `/`:
/// - `/boom` traps before it returns: no response head;
/// - `/timeout`, `/internal` and `/refused` return `err(connection-timeout)`, `err(internal-error(none))` and
///   `err(connection-refused)`;
/// - `/abort` returns a response, writes `partial` to its body, and traps once the connection took it;
/// - `/spin` loops for ever before it returns (serve's request deadline, Task 16);
/// - `/sleep` waits on monotonic-clock.wait-for(u64::MAX) before it returns: no guest code runs while it
///   waits (serve's request deadline, which the host's loop must see by itself);
/// - `/linger` answers as any other path, then waits for ever on a stream nobody reads (serve's post-response
///   grace, Task 16);
/// - any other path returns a response whose body is `ok\n`, trailers `ok(none)`.
/// The task.return of `result<own<response>, error-code>` is flat: the case, the own or the error's case,
/// then the error's payload (i32, i64, and four i32), zero here.
inline constexpr auto HttpServiceGuest = std::string_view { R"((component
  (import "wasi:http/types@0.3.2" (instance $types
    (export "fields" (type $fields (sub resource)))
    (export "request" (type $request (sub resource)))
    (export "response" (type $response (sub resource)))
    (type $dnsp (record (field "rcode" (option string)) (field "info-code" (option u16))))
    (export "DNS-error-payload" (type $dns-payload (eq $dnsp)))
    (type $tlsp (record (field "alert-id" (option u8)) (field "alert-message" (option string))))
    (export "TLS-alert-received-payload" (type $tls-payload (eq $tlsp)))
    (type $fsp (record (field "field-name" (option string)) (field "field-size" (option u32))))
    (export "field-size-payload" (type $field-size (eq $fsp)))
    (type $ecv (variant
      (case "DNS-timeout") (case "DNS-error" $dns-payload) (case "destination-not-found") (case "destination-unavailable")
      (case "destination-IP-prohibited") (case "destination-IP-unroutable") (case "connection-refused")
      (case "connection-terminated") (case "connection-timeout") (case "connection-read-timeout")
      (case "connection-write-timeout") (case "connection-limit-reached") (case "TLS-protocol-error")
      (case "TLS-certificate-error") (case "TLS-alert-received" $tls-payload) (case "HTTP-request-denied")
      (case "HTTP-request-length-required") (case "HTTP-request-body-size" (option u64))
      (case "HTTP-request-method-invalid") (case "HTTP-request-URI-invalid") (case "HTTP-request-URI-too-long")
      (case "HTTP-request-header-section-size" (option u32)) (case "HTTP-request-header-size" (option $field-size))
      (case "HTTP-request-trailer-section-size" (option u32)) (case "HTTP-request-trailer-size" $field-size)
      (case "HTTP-response-incomplete") (case "HTTP-response-header-section-size" (option u32))
      (case "HTTP-response-header-size" $field-size) (case "HTTP-response-body-size" (option u64))
      (case "HTTP-response-trailer-section-size" (option u32)) (case "HTTP-response-trailer-size" $field-size)
      (case "HTTP-response-transfer-coding" (option string)) (case "HTTP-response-content-coding" (option string))
      (case "HTTP-response-timeout") (case "HTTP-upgrade-failed") (case "HTTP-protocol-error") (case "loop-detected")
      (case "configuration-error") (case "internal-error" (option string))))
    (export "error-code" (type $e (eq $ecv)))
    (type $tf (future (result (option (own $fields)) (error $e))))
    (type $rf (future (result (error $e))))
    (export "[constructor]fields" (func (result (own $fields))))
    (export "[method]request.get-path-with-query"
      (func (param "self" (borrow $request)) (result (option string))))
    (export "[static]response.new" (func (param "headers" (own $fields)) (param "contents" (option (stream u8)))
      (param "trailers" $tf) (result (tuple (own $response) $rf))))))
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
    (export "wait-for" (func async (param "how-long" u64)))))
  (alias export $types "fields" (type $fields))
  (alias export $types "request" (type $request))
  (alias export $types "response" (type $response))
  (alias export $types "error-code" (type $e))
  (alias export $clock "wait-for" (func $wait-for))
  (type $s (stream u8))
  (type $tf (future (result (option (own $fields)) (error $e))))
  (type $answer (result (own $response) (error $e)))
  (alias export $types "[constructor]fields" (func $new-fields))
  (alias export $types "[method]request.get-path-with-query" (func $path))
  (alias export $types "[static]response.new" (func $response-new))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 40960))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $new-fields-l (canon lower (func $new-fields)))
  (core func $wait-for-l (canon lower (func $wait-for)))
  (core func $path-l (canon lower (func $path) (memory $mem) (realloc $realloc)))
  (core func $response-new-l (canon lower (func $response-new) (memory $mem)))
  (core func $s-new (canon stream.new $s))
  (core func $s-write (canon stream.write $s async (memory $mem)))
  (core func $s-drop-w (canon stream.drop-writable $s))
  (core func $tf-new (canon future.new $tf))
  (core func $tf-write (canon future.write $tf async (memory $mem)))
  (core func $tf-drop-w (canon future.drop-writable $tf))
  (core func $return (canon task.return (result $answer) (memory $mem)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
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
    (data (i32.const 1024) "partial")
    (data (i32.const 1040) "ok\n")
    ;; A stream's or a future's copy: its result, waiting while it is blocked.
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 65000)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 65004)))
    ;; Waits for ever: a write into a stream whose readable end nobody reads.
    (func $forever
      (local $pair i64) (local $out i32)
      (local.set $pair (call $s-new))
      (local.set $out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (drop (call $await (local.get $out) (call $s-write (local.get $out) (i32.const 1040) (i32.const 1)))))
    (func $fail (param $case i32)
      (call $return (i32.const 1) (local.get $case) (i32.const 0) (i64.const 0)
        (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0)))
    (func (export "handle") (param $request i32)
      (local $which i32) (local $pair i64) (local $body-in i32) (local $body-out i32)
      (local $trailers-in i32) (local $trailers-out i32)
      ;; option<string> at 64000: its case, then the pointer and the length.
      (call $path (local.get $request) (i32.const 64000))
      (if (i32.and (i32.ne (i32.load8_u (i32.const 64000)) (i32.const 0))
                   (i32.gt_u (i32.load (i32.const 64008)) (i32.const 1)))
        (then (local.set $which (i32.load8_u (i32.add (i32.load (i32.const 64004)) (i32.const 1))))))
      (if (i32.eq (local.get $which) (i32.const 98)) (then unreachable)) ;; b
      (if (i32.eq (local.get $which) (i32.const 116)) (then (call $fail (i32.const 8)) (return))) ;; t
      (if (i32.eq (local.get $which) (i32.const 105)) (then (call $fail (i32.const 38)) (return))) ;; i
      (if (i32.eq (local.get $which) (i32.const 114)) (then (call $fail (i32.const 6)) (return))) ;; r
      (if (i32.eq (local.get $which) (i32.const 115)) ;; s
        (then
          (if (i32.and (i32.gt_u (i32.load (i32.const 64008)) (i32.const 2))
                       (i32.eq (i32.load8_u (i32.add (i32.load (i32.const 64004)) (i32.const 2)))
                               (i32.const 108))) ;; sl
            (then (call $wait-for (i64.const -1))))
          (loop $spin (br $spin))))
      (local.set $pair (call $s-new))
      (local.set $body-in (i32.wrap_i64 (local.get $pair)))
      (local.set $body-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (local.set $pair (call $tf-new))
      (local.set $trailers-in (i32.wrap_i64 (local.get $pair)))
      (local.set $trailers-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $response-new (call $new-fields) (i32.const 1) (local.get $body-in) (local.get $trailers-in)
        (i32.const 64100))
      (call $return (i32.const 0) (i32.load (i32.const 64100)) (i32.const 0) (i64.const 0)
        (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0))
      (if (i32.eq (local.get $which) (i32.const 97)) ;; a
        (then
          (drop (call $await (local.get $body-out) (call $s-write (local.get $body-out) (i32.const 1024) (i32.const 7))))
          unreachable))
      (drop (call $await (local.get $body-out) (call $s-write (local.get $body-out) (i32.const 1040) (i32.const 3))))
      (call $s-drop-w (local.get $body-out))
      ;; ok(none): every byte of the value is zero.
      (drop (call $await (local.get $trailers-out) (call $tf-write (local.get $trailers-out) (i32.const 64400))))
      (call $tf-drop-w (local.get $trailers-out))
      (if (i32.eq (local.get $which) (i32.const 108)) (then (call $forever))))) ;; l
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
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
    (export "wait" (func $wait))))))
  (func $handle async (param "request" (own $request)) (result $answer)
    (canon lift (core func $i "handle") async (memory $mem) (realloc $realloc)))
  (instance $handler (export "handle" (func $handle)))
  (export "wasi:http/handler@0.3.2" (instance $handler)))
)" };

/// A middleware: its `handle` passes the request to the `handle` it imports (an async lower), and returns
/// what that returned: the response, or the error's case (every case the tests forward has no payload).
inline constexpr auto HttpMiddlewareGuest = std::string_view { R"((component
  (import "wasi:http/types@0.3.2" (instance $types
    (export "fields" (type $fields (sub resource)))
    (export "request" (type $request (sub resource)))
    (export "response" (type $response (sub resource)))
    (type $dnsp (record (field "rcode" (option string)) (field "info-code" (option u16))))
    (export "DNS-error-payload" (type $dns-payload (eq $dnsp)))
    (type $tlsp (record (field "alert-id" (option u8)) (field "alert-message" (option string))))
    (export "TLS-alert-received-payload" (type $tls-payload (eq $tlsp)))
    (type $fsp (record (field "field-name" (option string)) (field "field-size" (option u32))))
    (export "field-size-payload" (type $field-size (eq $fsp)))
    (type $ecv (variant
      (case "DNS-timeout") (case "DNS-error" $dns-payload) (case "destination-not-found") (case "destination-unavailable")
      (case "destination-IP-prohibited") (case "destination-IP-unroutable") (case "connection-refused")
      (case "connection-terminated") (case "connection-timeout") (case "connection-read-timeout")
      (case "connection-write-timeout") (case "connection-limit-reached") (case "TLS-protocol-error")
      (case "TLS-certificate-error") (case "TLS-alert-received" $tls-payload) (case "HTTP-request-denied")
      (case "HTTP-request-length-required") (case "HTTP-request-body-size" (option u64))
      (case "HTTP-request-method-invalid") (case "HTTP-request-URI-invalid") (case "HTTP-request-URI-too-long")
      (case "HTTP-request-header-section-size" (option u32)) (case "HTTP-request-header-size" (option $field-size))
      (case "HTTP-request-trailer-section-size" (option u32)) (case "HTTP-request-trailer-size" $field-size)
      (case "HTTP-response-incomplete") (case "HTTP-response-header-section-size" (option u32))
      (case "HTTP-response-header-size" $field-size) (case "HTTP-response-body-size" (option u64))
      (case "HTTP-response-trailer-section-size" (option u32)) (case "HTTP-response-trailer-size" $field-size)
      (case "HTTP-response-transfer-coding" (option string)) (case "HTTP-response-content-coding" (option string))
      (case "HTTP-response-timeout") (case "HTTP-upgrade-failed") (case "HTTP-protocol-error") (case "loop-detected")
      (case "configuration-error") (case "internal-error" (option string))))
    (export "error-code" (type $e (eq $ecv)))))
  (alias export $types "request" (type $request))
  (alias export $types "response" (type $response))
  (alias export $types "error-code" (type $e))
  (type $answer (result (own $response) (error $e)))
  (import "wasi:http/handler@0.3.2" (instance $upstream
    (export "handle" (func async (param "request" (own $request)) (result $answer)))))
  (alias export $upstream "handle" (func $forward))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 40960))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $forward-l (canon lower (func $forward) async (memory $mem) (realloc $realloc)))
  (core func $subtask-drop (canon subtask.drop))
  (core func $return (canon task.return (result $answer) (memory $mem)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "return" (func $return (param i32 i32 i32 i64 i32 i32 i32 i32)))
    (import "" "forward" (func $forward (param i32 i32) (result i32)))
    (import "" "subtask-drop" (func $subtask-drop (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    ;; A subtask's end: waits until it returned, then drops it.
    (func $await-subtask (param $status i32)
      (local $set i32) (local $task i32)
      (if (i32.eq (i32.and (local.get $status) (i32.const 15)) (i32.const 2))
        (then (return)))
      (local.set $task (i32.shr_u (local.get $status) (i32.const 4)))
      (local.set $set (call $set-new))
      (call $join (local.get $task) (local.get $set))
      (block $returned
        (loop $more
          (drop (call $wait (local.get $set) (i32.const 65000)))
          (br_if $returned (i32.eq (i32.load (i32.const 65004)) (i32.const 2)))
          (br $more)))
      (call $join (local.get $task) (i32.const 0))
      (call $subtask-drop (local.get $task)))
    (func (export "handle") (param $request i32)
      ;; result<own<response>, error-code> at 64000: its case, then the own or the error's case at 64008.
      (call $await-subtask (call $forward (local.get $request) (i32.const 64000)))
      (if (i32.eqz (i32.load8_u (i32.const 64000)))
        (then (call $return (i32.const 0) (i32.load (i32.const 64008)) (i32.const 0) (i64.const 0)
                (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0)))
        (else (call $return (i32.const 1) (i32.load8_u (i32.const 64008)) (i32.const 0) (i64.const 0)
                (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0))))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "forward" (func $forward-l))
    (export "subtask-drop" (func $subtask-drop))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func $handle async (param "request" (own $request)) (result $answer)
    (canon lift (core func $i "handle") async (memory $mem) (realloc $realloc)))
  (instance $handler (export "handle" (func $handle)))
  (export "wasi:http/handler@0.3.2" (instance $handler)))
)" };

} // namespace isoline::wasi::http::testing
