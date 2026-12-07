;; unshared-atomics (P21 D14, blocking, one agent): atomic-counter's loop on a memory that is not shared, which
;; D3 lowers to plain accesses.
(module
  (memory 1 4)
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $i i32)
    (local.set $i (i32.const 10000000))
    (loop $next
      (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
      (br_if $next (local.tee $i (i32.sub (local.get $i) (i32.const 1)))))
    (i64.extend_i32_u (i32.atomic.load (i32.const 0)))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
