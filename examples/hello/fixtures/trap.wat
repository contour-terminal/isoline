;; SPDX-License-Identifier: Apache-2.0
;; A guest whose greet() traps: the host reports the trap and fails.
(module
  (func (export "greet") unreachable)
  (func (export "fib") (param i32) (result i64) i64.const 0))
