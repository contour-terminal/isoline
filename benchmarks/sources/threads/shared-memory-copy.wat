;; shared-memory-copy (P21 D14, blocking, one agent): memory.copy on a shared memory, D5's bulk path: 32 KiB
;; forward, without overlap, 20'000 times.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $round i32)
    (memory.fill (i32.const 0) (i32.const 0x5A) (i32.const 32768))
    (local.set $round (i32.const 20000))
    (loop $rounds
      (i32.store8 (i32.const 0) (local.get $round))
      (memory.copy (i32.const 32768) (i32.const 0) (i32.const 32768))
      (br_if $rounds (local.tee $round (i32.sub (local.get $round) (i32.const 1)))))
    (i64.load (i32.const 32768))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
