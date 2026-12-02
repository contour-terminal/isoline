;; SPDX-License-Identifier: Apache-2.0
;; A guest that imports env.log with another signature than the host defines: it loads, but cannot be
;; instantiated.
(module
  (import "env" "log" (func $log (param i32)))
  (func (export "greet") (call $log (i32.const 0)))
  (func (export "fib") (param i32) (result i64) i64.const 0))
