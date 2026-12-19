;; atomic-load-acquire-loop (P21 D14, blocking, one agent): atomic loads (sequentially consistent, the only
;; ordering WebAssembly has, so at least acquire) summed over a 64-entry window.
(module
  (import "env" "mem" (memory 1 4 shared))
  ;; The agent ABI of the threads lanes (tests/differential/ThreadsObservation.hpp): agent(index) returns five
  ;; i64 digests; the first is the kernel's checksum.
  (func (export "agent") (param $agent i32) (result i64 i64 i64 i64 i64)
    (local $i i32)
    (local $sum i64)
    (local.set $i (i32.const 10000000))
    (loop $next
      (local.set $sum (i64.add (local.get $sum)
                               (i64.extend_i32_u (i32.atomic.load (i32.and (i32.shl (local.get $i) (i32.const 2))
                                                                           (i32.const 252))))))
      (br_if $next (local.tee $i (i32.sub (local.get $i) (i32.const 1)))))
    (local.get $sum)
    (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)))
