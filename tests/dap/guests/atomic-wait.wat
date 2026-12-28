;; SPDX-License-Identifier: Apache-2.0
;; A core module that waits, without a deadline, for a notification nobody sends.
(module
  (memory (export "memory") 1 1 shared)
  (func (export "run")
    (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))))
