;; SPDX-License-Identifier: Apache-2.0
;; A guest whose greet() asks env.log to print bytes past the end of its memory: the host refuses the call
;; rather than read outside the memory.
(module
  (import "env" "log" (func $log (param i32 i32)))
  (memory 1)
  (func (export "greet") (call $log (i32.const 65530) (i32.const 100)))
  (func (export "fib") (param i32) (result i64) i64.const 0))
