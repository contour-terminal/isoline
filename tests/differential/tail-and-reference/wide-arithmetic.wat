;; Wide arithmetic: 128-bit additions and subtractions with their carries and borrows, and wide products,
;; chained, and through a call and a tail call of two results.
(module
  (type $pair (func (param i64 i64) (result i64 i64)))
  (func $square (type $pair) (i64.mul_wide_u (local.get 0) (local.get 1)))
  (func (export "add128") (param i64 i64 i64 i64) (result i64 i64)
    (i64.add128 (local.get 0) (local.get 1) (local.get 2) (local.get 3)))
  (func (export "sub128") (param i64 i64 i64 i64) (result i64 i64)
    (i64.sub128 (local.get 0) (local.get 1) (local.get 2) (local.get 3)))
  (func (export "mulWideS") (param i64 i64) (result i64 i64) (i64.mul_wide_s (local.get 0) (local.get 1)))
  (func (export "mulWideU") (param i64 i64) (result i64 i64) (i64.mul_wide_u (local.get 0) (local.get 1)))
  (func (export "chain") (param i64 i64) (result i64 i64)
    (i64.add128 (call $square (local.get 0) (local.get 1)) (i64.mul_wide_s (local.get 1) (local.get 0))))
  (func (export "tail") (param i64 i64) (result i64 i64)
    (return_call $square (local.get 1) (local.get 0)))
)
