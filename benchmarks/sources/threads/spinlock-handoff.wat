;; spinlock-handoff (P21 D14, published only, four agents): a compare-and-exchange spinlock at 0 guarding a
;; plain counter at 4, taken 200'000 times by each agent.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $i i32)
    (local.set $i (i32.const 200000))
    (loop $next
      (loop $acquire
        (br_if $acquire (i32.atomic.rmw.cmpxchg (i32.const 0) (i32.const 0) (i32.const 1))))
      (i32.store (i32.const 4) (i32.add (i32.load (i32.const 4)) (i32.const 1)))
      (i32.atomic.store (i32.const 0) (i32.const 0))
      (br_if $next (local.tee $i (i32.sub (local.get $i) (i32.const 1)))))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
