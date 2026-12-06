;; contended-counter (P21 D14, published only, four agents): every agent adds to one counter, 2'000'000 times.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $i i32)
    (local.set $i (i32.const 2000000))
    (loop $next
      (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
      (br_if $next (local.tee $i (i32.sub (local.get $i) (i32.const 1)))))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
