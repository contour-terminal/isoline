;; atomic-cas-loop (P21 D14, blocking, one agent): an increment by compare-and-exchange, retried until it holds.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $i i32)
    (local $old i32)
    (local.set $i (i32.const 10000000))
    (loop $next
      (loop $retry
        (local.set $old (i32.atomic.load (i32.const 0)))
        (br_if $retry (i32.ne (local.get $old)
                              (i32.atomic.rmw.cmpxchg (i32.const 0) (local.get $old)
                                                      (i32.add (local.get $old) (i32.const 1))))))
      (br_if $next (local.tee $i (i32.sub (local.get $i) (i32.const 1)))))
    (i64.extend_i32_u (i32.atomic.load (i32.const 0)))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
