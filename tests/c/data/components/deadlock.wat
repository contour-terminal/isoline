;; SPDX-License-Identifier: Apache-2.0
;; An async export that waits on an empty waitable set (the spec suite's async/deadlock.wast, its component $C):
;; called synchronously, its store's loop cannot progress, and the call traps "deadlock detected".
(component
  (core module $Memory (memory (export "mem") 1))
  (core instance $memory (instantiate $Memory))
  (core module $CM
    (import "" "mem" (memory 1))
    (import "" "waitable-set.new" (func $waitable-set.new (result i32)))
    (func (export "f") (result i32)
      (local $ws i32)
      (local.set $ws (call $waitable-set.new))
      (i32.or (i32.const 2) (i32.shl (local.get $ws) (i32.const 4)))
    )
    (func (export "cb") (param i32 i32 i32) (result i32) unreachable)
  )
  (canon waitable-set.new (core func $waitable-set.new))
  (core instance $cm (instantiate $CM (with "" (instance
    (export "mem" (memory $memory "mem"))
    (export "waitable-set.new" (func $waitable-set.new))
  ))))
  (func (export "f") async (result u32) (canon lift
    (core func $cm "f") async (memory (core memory $memory "mem")) (callback (core func $cm "cb"))
  ))
)
