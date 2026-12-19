;; shared-memory-fill (P21 D14, blocking, one agent): memory.fill on a shared memory, D5's bulk path: 48 KiB
;; at an unaligned start, a new byte each time, 20'000 times.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $round i32)
    (local.set $round (i32.const 20000))
    (loop $rounds
      (memory.fill (i32.const 3) (local.get $round) (i32.const 49152))
      (br_if $rounds (local.tee $round (i32.sub (local.get $round) (i32.const 1)))))
    (i64.load (i32.const 49152))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
