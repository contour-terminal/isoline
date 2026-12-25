;; SPDX-License-Identifier: Apache-2.0
;; A component exporting hello: func() -> string, which returns "Hello, World!" (tests/c/component_test.c).
(component
  (core module $M
    (memory (export "mem") 1)
    (data (i32.const 16) "Hello, World!")
    (func (export "hello") (result i32)
      (i32.store (i32.const 0) (i32.const 16))
      (i32.store (i32.const 4) (i32.const 13))
      (i32.const 0)
    )
  )
  (core instance $m (instantiate $M))
  (func (export "hello") (result string) (canon lift (core func $m "hello") (memory (core memory $m "mem"))))
)
