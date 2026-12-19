;; shared-array-sum (P21 D14, blocking, one agent): plain loads on a shared memory, the bound strategy of D4
;; and D9: a page of i32s filled, then summed 640 times.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $at i32)
    (local $round i32)
    (local $sum i64)
    (loop $fill
      (i32.store (local.get $at) (local.get $at))
      (br_if $fill (i32.lt_u (local.tee $at (i32.add (local.get $at) (i32.const 4))) (i32.const 65536))))
    (local.set $round (i32.const 640))
    (loop $rounds
      (local.set $at (i32.const 0))
      (loop $sum
        (local.set $sum (i64.add (local.get $sum) (i64.extend_i32_u (i32.load (local.get $at)))))
        (br_if $sum (i32.lt_u (local.tee $at (i32.add (local.get $at) (i32.const 4))) (i32.const 65536))))
      (br_if $rounds (local.tee $round (i32.sub (local.get $round) (i32.const 1)))))
    (local.get $sum)
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
