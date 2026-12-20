;; The native runner's self-test (tests/CMakeLists.txt, spec-native-pending*): a module an engine refuses
;; for GC (the compiled engine until P20b) and every command using it, by name, as the current module or
;; through a registration, skip there (once: pend); an engine running GC runs all; a plain module after it runs.
(module $G
  (type $s (struct (field i32)))
  (func (export "make") (result i32) (struct.get $s 0 (struct.new $s (i32.const 7)))))
(assert_return (invoke "make") (i32.const 7))
(register "g" $G)
(module (import "g" "make" (func (result i32))))
(assert_unlinkable (module (import "g" "make" (func))) "incompatible import type")
(assert_invalid (module (func (drop (struct.new 0)))) "non-structure type")
(module (func (export "f") (result i32) (i32.const 1)))
(assert_return (invoke "f") (i32.const 1))
(assert_return (invoke $G "make") (i32.const 7))
(module definition $D (func (export "make") (result i32) (ref.test (ref i31) (ref.i31 (i32.const 1)))))
(module instance $I $D)
(assert_return (invoke $I "make") (i32.const 1))
