;; Lanes and memory: splats, lane extraction and replacement of every shape, vector loads and stores of every
;; form at an address from the argument (within the first page, now and then past it: a trap), and vectors
;; live across a call and a loop's back edge, selected between.
(module
  (memory 1)
  (global $acc (mut v128) (v128.const i64x2 0x0123456789abcdef 0x0fedcba987654321))
  (func $mix (param v128 v128) (result v128)
    (i32x4.add (local.get 0) (i8x16.swizzle (local.get 1) (local.get 0))))
  (func (export "splatExtract") (param i32 i64 v128) (result i64)
    (i64.add
      (i64.add (i64.extend_i32_s (i8x16.extract_lane_s 15 (i8x16.splat (local.get 0))))
               (i64.extend_i32_u (i16x8.extract_lane_u 3 (local.get 2))))
      (i64.add (i64x2.extract_lane 1 (i64x2.splat (local.get 1)))
               (i64.extend_i32_u (i32x4.extract_lane 2 (local.get 2))))))
  (func (export "replace") (param v128 i32 i64 f32 f64) (result v128)
    (f64x2.replace_lane 0
      (i64x2.replace_lane 1
        (i32x4.replace_lane 3
          (i16x8.replace_lane 7 (i8x16.replace_lane 0 (local.get 0) (local.get 1)) (local.get 1))
          (i32.reinterpret_f32 (local.get 3)))
        (local.get 2))
      (f64.reinterpret_i64 (i64.reinterpret_f64 (local.get 4)))))
  (func (export "floatLanes") (param v128) (result i64)
    (i64.xor
      (i64.reinterpret_f64 (f64x2.extract_lane 1 (local.get 0)))
      (i64.extend_i32_u (i32.reinterpret_f32 (f32x4.extract_lane 2 (local.get 0))))))
  (func (export "storeLoad") (param i32 v128) (result v128)
    (local $at i32)
    (local.set $at (i32.and (local.get 0) (i32.const 0x1ffff)))
    (v128.store offset=3 (local.get $at) (local.get 1))
    (v128.store8_lane offset=40 5 (local.get $at) (local.get 1))
    (v128.store64_lane offset=48 align=1 1 (local.get $at) (local.get 1))
    (v128.xor
      (v128.xor (v128.load offset=1 align=1 (local.get $at)) (v128.load8_splat offset=7 (local.get $at)))
      (v128.xor
        (v128.load8x8_s offset=2 (local.get $at))
        (v128.load32_lane offset=44 2 (local.get $at) (v128.load64_zero offset=9 (local.get $at))))))
  (func (export "loadForms") (param i32) (result v128)
    (local $at i32)
    (local.set $at (i32.and (local.get 0) (i32.const 0xffff)))
    (v128.or
      (v128.and (v128.load16x4_u (local.get $at)) (v128.load32x2_s offset=6 (local.get $at)))
      (v128.xor (v128.load16_splat offset=1 (local.get $at))
                (v128.load16_lane 4 (local.get $at) (v128.load32_zero offset=11 (local.get $at))))))
  (func (export "acrossALoop") (param v128 v128 i32) (result v128)
    (local $a v128) (local $b v128) (local $n i32)
    (local.set $a (local.get 0))
    (local.set $b (local.get 1))
    (local.set $n (i32.and (local.get 2) (i32.const 31)))
    (block $done
      (loop $again
        (br_if $done (i32.eqz (local.get $n)))
        (local.set $a (call $mix (local.get $a) (local.get $b)))
        (local.set $b (select (result v128) (local.get $b) (i64x2.add (local.get $a) (local.get $b))
                              (i32.and (local.get $n) (i32.const 1))))
        (global.set $acc (v128.xor (global.get $acc) (local.get $a)))
        (local.set $n (i32.sub (local.get $n) (i32.const 1)))
        (br $again)))
    (v128.xor (global.get $acc) (v128.xor (local.get $a) (local.get $b))))
)
