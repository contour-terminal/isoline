;; The native runner's self-test (tests/CMakeLists.txt, spec-native-pending-invalid*): a GC refusal comes
;; after validation, so it never answers an assertion that the module is invalid; this module
;; ((type (struct)) (func (drop (struct.new 0)))) is valid, and the assertion fails on every engine.
(assert_invalid
  (module binary
    "\00asm" "\01\00\00\00"
    "\01\06\02\5f\00\60\00\00"
    "\03\02\01\01"
    "\0a\08\01\06\00\fb\00\00\1a\0b")
  "type mismatch")
