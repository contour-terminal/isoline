;; SPDX-License-Identifier: Apache-2.0
;; A guest that is valid text but not a valid module (greet returns an i64 where it declares an i32): the
;; engine refuses to load it.
(module
  (func (export "greet") (result i32) i64.const 0)
  (func (export "fib") (param i32) (result i64) i64.const 0))
