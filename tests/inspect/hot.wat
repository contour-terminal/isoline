;; SPDX-License-Identifier: Apache-2.0
;; The perf attribution tests' workload: nearly all of its time is in $hot_loop, a loop of arithmetic, so that a
;; profile of it attributes most samples to that one symbol of the generated code.
(module
  (func $hot_loop (param $n i32) (result i32) (local $acc i32)
    (loop $again
      (local.set $acc (i32.add (i32.mul (local.get $acc) (i32.const 31)) (local.get $n)))
      (br_if $again (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (local.get $acc))
  (func (export "run") (result i32) (call $hot_loop (i32.const 200000000))))
