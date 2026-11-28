;; Derived by scripts/derive-spec-tests.py from tests/spec/wasm3/core/bulk-memory/table-sub (sha256 e40ed421ae67bd38f30b4830155134ff330f3f3f85b0f307ecdd6cb1a0d4ffe5), the verbatim import
;; of the suite's test/core/bulk-memory/table-sub.wast: its uses of typed function references and exception handling,
;; which the compiled engine defers to P5b, stripped. Do not edit; regenerate with --update.
(module
  (type $t (func))
  (table $t1 10 (ref null func))
  (elem $el funcref)
)

(assert_invalid
  (module
    (table $t1 10 funcref)
    (table $t2 10 externref)
    (func $f
      (table.copy $t1 $t2 (i32.const 0) (i32.const 1) (i32.const 2))
    )
  )
  "type mismatch"
)

(assert_invalid
  (module
    (table $t 10 funcref)
    (elem $el externref)
    (func $f
      (table.init $t $el (i32.const 0) (i32.const 1) (i32.const 2))
    )
  )
  "type mismatch"
)
