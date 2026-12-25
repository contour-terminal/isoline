;; SPDX-License-Identifier: Apache-2.0
;; Echoes (tests/c/component_call_test.c): each export returns its argument. A record of more flat values than
;; a call passes in registers is passed and returned through memory, so its core function returns the pointer it
;; was given; strings and lists land in memory through a bump allocator. "trap" traps, "unreachable-later"
;; traps on its second call.
(component
  (core module $M
    (memory (export "mem") 4)
    (global $next (mut i32) (i32.const 1024))
    (func (export "realloc") (param i32 i32) (param $align i32) (param $size i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.sub (local.get $align) (i32.const 1)))
                              (i32.sub (i32.const 0) (local.get $align))))
      (global.set $next (i32.add (local.get $at) (local.get $size)))
      (local.get $at))
    (func (export "echo-u64") (param i64) (result i64) (local.get 0))
    (func (export "echo-string") (param i32 i32) (result i32)
      (i32.store (i32.const 0) (local.get 0))
      (i32.store (i32.const 4) (local.get 1))
      (i32.const 0))
    (func (export "echo-pointer") (param i32) (result i32) (local.get 0))
    (func (export "trap") unreachable)
  )
  (core instance $m (instantiate $M))
  (type $choice (variant (case "none") (case "num" u32) (case "name" string)))
  (export $choice' "choice" (type $choice))
  (type $colour (enum "red" "green" "blue"))
  (export $colour' "colour" (type $colour))
  (type $perms (flags "r" "w" "x"))
  (export $perms' "perms" (type $perms))
  (type $kinds (record
    (field "b" bool) (field "s8" s8) (field "u8" u8) (field "s16" s16) (field "u16" u16) (field "s32" s32)
    (field "u32" u32) (field "s64" s64) (field "u64" u64) (field "f32" f32) (field "f64" f64) (field "c" char)
    (field "text" string) (field "bytes" (list u8)) (field "words" (list string))
    (field "pair" (tuple u8 string)) (field "choice" $choice') (field "colour" $colour')
    (field "maybe" (option u16)) (field "outcome" (result u32 (error string))) (field "perms" $perms')))
  (export $kinds' "kinds" (type $kinds))
  (func (export "echo-u64") (param "x" u64) (result u64) (canon lift (core func $m "echo-u64")))
  (func (export "echo-string") (param "x" string) (result string)
    (canon lift (core func $m "echo-string") (memory (core memory $m "mem")) (realloc (core func $m "realloc"))))
  (func (export "echo-kinds") (param "x" $kinds') (result $kinds')
    (canon lift (core func $m "echo-pointer") (memory (core memory $m "mem")) (realloc (core func $m "realloc"))))
  (func (export "trap") (canon lift (core func $m "trap")))
)
