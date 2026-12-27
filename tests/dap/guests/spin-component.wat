;; SPDX-License-Identifier: Apache-2.0
;; A wasip3 command that never ends and never waits.
(component
  (core module $m
    (func (export "run") (result i32)
      (loop $again (br $again))
      (unreachable)))
  (core instance $i (instantiate $m))
  (func $run async (result (result)) (canon lift (core func $i "run")))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance)))
