;; SPDX-License-Identifier: Apache-2.0
;; A wasip3 command that sleeps for an hour.
(component
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
    (export "wait-for" (func async (param "how-long" u64)))))
  (alias export $clock "wait-for" (func $wait-for))
  (core func $wait-for-l (canon lower (func $wait-for)))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "wait-for" (func $wait-for (param i64)))
    (import "" "return" (func $return (param i32)))
    (func (export "run")
      (call $wait-for (i64.const 3600000000000))
      (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "wait-for" (func $wait-for-l))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance)))
