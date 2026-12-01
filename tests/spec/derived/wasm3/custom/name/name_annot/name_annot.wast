;; Derived by scripts/derive-spec-tests.py from tests/spec/wasm3/custom/name/name_annot (sha256 5f4f08c001ed3cf2fd3b3eb93ea8a09cd5b9faaa7e94ab8a205c9c04776b655f), the verbatim import
;; of the suite's test/custom/name/name_annot.wast: its uses of typed function references and exception handling,
;; which the compiled engine defers to P5b, stripped. Do not edit; regenerate with --update.
;; Module names

(module (@name "Modül"))

(module $moduel (@name "Modül"))

(assert_malformed_custom
  (module quote "(module (@name \"M1\") (@name \"M2\"))")
  "@name annotation: multiple module"
)

(assert_malformed_custom
  (module quote "(module (func) (@name \"M\"))")
  "misplaced @name annotation"
)

(assert_malformed_custom
  (module quote "(module (start $f (@name \"M\")) (func $f))")
  "misplaced @name annotation"
)


;; Function names

(module
  (type $t (func))
  (func (@name "λ") (type $t))
  (func $lambda (@name "λ") (type $t))
)


;; Tag names

(module
  (type $t (func))
)
