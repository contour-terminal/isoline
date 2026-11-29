;; SPDX-License-Identifier: Apache-2.0
;; The module the inspection tests dump: an import, named and unnamed functions, and a br_table, whose jump
;; table is data within its function's code.
(module
  (import "host" "f" (func $host (param i32) (result i32)))
  (func $square (export "square") (param i32) (result i32) (i32.mul (local.get 0) (local.get 0)))
  (func (result i32) (i32.const 7))
  (func $switch (export "switch") (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))
      (return (i32.const 10))) (return (i32.const 20))) (i32.const 30)))
