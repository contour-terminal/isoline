;; wait-notify-pingpong (P21 D14, blocking, two agents): the turn at 0 passes between agent 0 and agent 1,
;; 20'000 round trips; each waits for its turn with memory.atomic.wait32 and hands it over with
;; memory.atomic.notify.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $round i32)
    (local $turn i32)
    (local.set $round (i32.const 20000))
    (loop $rounds
      (block $mine
        (loop $wait
          (br_if $mine (i32.eq (local.tee $turn (i32.atomic.load (i32.const 0))) (local.get $agent)))
          (drop (memory.atomic.wait32 (i32.const 0) (local.get $turn) (i64.const -1)))
          (br $wait)))
      (i32.atomic.store (i32.const 0) (i32.sub (i32.const 1) (local.get $agent)))
      (drop (memory.atomic.notify (i32.const 0) (i32.const 1)))
      (br_if $rounds (local.tee $round (i32.sub (local.get $round) (i32.const 1)))))
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
