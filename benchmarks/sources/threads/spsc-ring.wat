;; spsc-ring (P21 D14, blocking, two agents): agent 0 produces 1'000'000 values into a ring of 1024 slots at
;; 64, agent 1 consumes and sums them. The producer's index is at 0, the consumer's at 4, each written by
;; its owner alone and read atomically by the other; the slots are plain.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $k i32)
    (local $sum i64)
    (if (i32.eqz (local.get $agent))
      (then
        (loop $produce
          (loop $full
            (br_if $full (i32.eq (i32.sub (local.get $k) (i32.atomic.load (i32.const 4))) (i32.const 1024))))
          (i32.store offset=64 (i32.shl (i32.and (local.get $k) (i32.const 1023)) (i32.const 2)) (local.get $k))
          (i32.atomic.store (i32.const 0) (local.tee $k (i32.add (local.get $k) (i32.const 1))))
          (br_if $produce (i32.lt_u (local.get $k) (i32.const 1000000)))))
      (else
        (loop $consume
          (loop $empty
            (br_if $empty (i32.eq (local.get $k) (i32.atomic.load (i32.const 0)))))
          (local.set $sum (i64.add (local.get $sum)
                                   (i64.extend_i32_u (i32.load offset=64 (i32.shl (i32.and (local.get $k) (i32.const 1023))
                                                                                  (i32.const 2))))))
          (i32.atomic.store (i32.const 4) (local.tee $k (i32.add (local.get $k) (i32.const 1))))
          (br_if $consume (i32.lt_u (local.get $k) (i32.const 1000000))))))
    (local.get $sum)
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
