;; shared-memory-copy-backward (P21 D14, blocking, one agent): an overlapping memory.copy whose destination
;; lies above its source, which must copy from the end down: 48 KiB moved up by 1 KiB, 20'000 times.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $round i32)
    (memory.fill (i32.const 0) (i32.const 0x5A) (i32.const 49152))
    (local.set $round (i32.const 20000))
    (loop $rounds
      (i32.store8 (i32.const 0) (local.get $round))
      (memory.copy (i32.const 1024) (i32.const 0) (i32.const 49152))
      (br_if $rounds (local.tee $round (i32.sub (local.get $round) (i32.const 1)))))
    (i64.load (i32.const 49152))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
