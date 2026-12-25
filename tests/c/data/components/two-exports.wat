;; SPDX-License-Identifier: Apache-2.0
;; A component exporting two functions and importing one (tests/c/component_test.c): imports and exports
;; described in definition order.
(component
  (import "host-add" (func $add (param "a" u32) (param "b" u32) (result u32)))
  (core module $M
    (func (export "first") (result i32) (i32.const 1))
    (func (export "second") (param i32) (result i32) (local.get 0))
  )
  (core instance $m (instantiate $M))
  (func (export "first") (result u32) (canon lift (core func $m "first")))
  (func (export "second") (param "x" u32) (result u32) (canon lift (core func $m "second")))
)
