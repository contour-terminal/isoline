;; The native runner's self-test (tests/CMakeLists.txt, spec-native-pending): a module the engine refuses
;; for work a later P20 task does is pending, and so is every command that uses it, by name, as the current
;; module or through a registration; a plain module after it runs.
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
