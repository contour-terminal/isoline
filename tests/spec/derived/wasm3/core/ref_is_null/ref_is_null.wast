;; Derived by scripts/derive-spec-tests.py from tests/spec/wasm3/core/ref_is_null (sha256 876a66f7cd8cce163d62a2e8c2c4023a9aaf83c0b502f01521c7e689ee11d94f), the verbatim import
;; of the suite's test/core/ref_is_null.wast: its uses of typed function references and exception handling,
;; which the compiled engine defers to P5b, stripped. Do not edit; regenerate with --update.
(module
  (type $t (func))
  (func $dummy)

  (func $f1 (export "funcref") (param $x funcref) (result i32)
    (ref.is_null (local.get $x))
  )
  (func $f2 (export "externref") (param $x externref) (result i32)
    (ref.is_null (local.get $x))
  )

  (table $t1 2 funcref)
  (table $t2 2 externref)
  (elem (table $t1) (i32.const 1) func $dummy)

  (func (export "init") (param $r externref)
    (table.set $t2 (i32.const 1) (local.get $r))
  )

  (func (export "funcref-elem") (param $x i32) (result i32)
    (call $f1 (table.get $t1 (local.get $x)))
  )
  (func (export "externref-elem") (param $x i32) (result i32)
    (call $f2 (table.get $t2 (local.get $x)))
  )
)

(assert_return (invoke "funcref" (ref.null func)) (i32.const 1))
(assert_return (invoke "externref" (ref.null extern)) (i32.const 1))
;; derived: dropped a command that uses a feature P5 defers (was line 46)

(assert_return (invoke "externref" (ref.extern 1)) (i32.const 0))

(invoke "init" (ref.extern 0))

(assert_return (invoke "funcref-elem" (i32.const 0)) (i32.const 1))
(assert_return (invoke "externref-elem" (i32.const 0)) (i32.const 1))
;; derived: dropped a command that uses a feature P5 defers (was line 54)

(assert_return (invoke "funcref-elem" (i32.const 1)) (i32.const 0))
(assert_return (invoke "externref-elem" (i32.const 1)) (i32.const 0))
;; derived: dropped a command that uses a feature P5 defers (was line 58)

;; derived: dropped a command that uses a feature P5 defers (was line 60)

;; derived: dropped a command that uses a feature P5 defers (was line 62)
;; derived: dropped a command that uses a feature P5 defers (was line 63)
;; derived: dropped a command that uses a feature P5 defers (was line 64)

;; derived: dropped a command that uses a feature P5 defers (was line 66)
;; derived: dropped a command that uses a feature P5 defers (was line 67)
;; derived: dropped a command that uses a feature P5 defers (was line 68)


(module
  (type $t (func))
)

(assert_invalid
  (module (func $ref-vs-num (param i32) (ref.is_null (local.get 0))))
  "type mismatch"
)
(assert_invalid
  (module (func $ref-vs-empty (ref.is_null)))
  "type mismatch"
)
