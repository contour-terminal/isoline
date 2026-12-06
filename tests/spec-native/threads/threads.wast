(module $Counter (func (export "seven") (result i32) (i32.const 7)))
(thread $Own
  (module (func (export "eight") (result i32) (i32.const 8)))
  (assert_return (invoke "eight") (i32.const 8))
  (assert_return (invoke "eight") (i32.const 9)))
(wait $Own)
(thread $Blind
  (assert_return (invoke $Counter "seven") (i32.const 7)))
(wait $Blind)
(assert_return (invoke "seven") (i32.const 7))
(wait $Nobody)
