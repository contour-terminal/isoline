// SPDX-License-Identifier: Apache-2.0
#pragma once

// The garbage-collection module both backends' GC suites select and run (P20b Tasks 23 and 24): every GC
// instruction in functions that each take an i32 and return one, over fields and elements of v128 too (a
// 16-byte element's scaled index, a vector field at a displacement each addressing form of arm64 reaches,
// and a struct past the inline allocation's bytes). Test support, linked into no shipped binary.

#include <array>
#include <cstdint>
#include <string_view>

namespace isoline::compiler::testing
{

/// A module whose functions use every GC instruction, each taking an i32 and returning one: what the rows
/// are selected from and the compiled code is run against the reference interpreter by.
inline constexpr auto GcModule = std::string_view { R"((module
  (type $s (sub (struct (field (mut i32)) (field (mut (ref null $s))))))
  (type $t (sub $s (struct (field (mut i32)) (field (mut (ref null $s))) (field i64))))
  (type $a (array (mut i32)))
  (type $w (array (mut i16)))
  (type $fa (array (mut funcref)))
  (type $f (func (result i32)))
  (type $vs (struct (field (mut v128))))
  (type $va (array (mut v128)))
  (type $b1 (struct
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field (mut v128))))
  (type $b2 (struct
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64)
    (field (mut v128))))
  (data $d "\01\00\00\00\02\00\00\00\03\00\00\00")
  (data $d16 "\01\02\03\04\05\06\07\08\09\0a\0b\0c\0d\0e\0f\10"
             "\11\12\13\14\15\16\17\18\19\1a\1b\1c\1d\1e\1f\20")
  (elem $e func $f0)
  (func $f0 (type $f) (i32.const 7))
  (func (param i32) (result i32)
    (local $x (ref null $s))
    (local.set $x (struct.new $s (local.get 0) (ref.null $s)))
    (struct.set $s 1 (local.get $x) (local.get $x))
    (struct.set $s 0 (local.get $x) (i32.add (local.get 0) (i32.const 1)))
    (i32.add (struct.get $s 0 (local.get $x))
             (struct.get $s 0 (struct.get $s 1 (local.get $x)))))
  (func (param i32) (result i32)
    (local $y (ref null $a))
    (local $p (ref null $w))
    (local.set $y (array.new $a (local.get 0) (i32.const 3)))
    (array.set $a (local.get $y) (i32.const 0) (i32.const 5))
    (drop (array.new_default $a (i32.const 2)))
    (local.set $p (array.new_fixed $w 2 (i32.const -1) (i32.const 2)))
    (drop (array.new_data $a $d (i32.const 0) (i32.const 2)))
    (array.fill $a (local.get $y) (i32.const 1) (i32.const 9) (i32.const 1))
    (array.copy $a $a (local.get $y) (i32.const 2) (local.get $y) (i32.const 0) (i32.const 1))
    (array.init_data $a $d (local.get $y) (i32.const 0) (i32.const 8) (i32.const 1))
    (i32.add (i32.add (i32.add (array.get $a (local.get $y) (i32.const 0))
                               (i32.mul (array.get $a (local.get $y) (i32.const 1)) (i32.const 10)))
                      (i32.mul (array.get $a (local.get $y) (i32.const 2)) (i32.const 100)))
             (i32.add (array.len (local.get $y)) (array.get_s $w (local.get $p) (i32.const 0)))))
  (func (param i32) (result i32)
    (local $o anyref)
    (local.set $o (if (result anyref) (local.get 0)
                    (then (struct.new $t (i32.const 1) (ref.null $s) (i64.const 2)))
                    (else (ref.i31 (i32.const 5)))))
    (i32.add
      (i32.add (ref.test (ref $s) (local.get $o))
               (i32.shl (ref.test (ref null eq) (local.get $o)) (i32.const 1)))
      (i32.add (i32.shl (ref.test (ref $a) (local.get $o)) (i32.const 2))
               (i32.add (i32.shl (ref.test (ref $f) (ref.func $f0)) (i32.const 3))
                        (i32.shl (ref.test (ref i31) (local.get $o)) (i32.const 4))))))
  (func (param i32) (result i32)
    (local $i (ref i31))
    (local.set $i (ref.i31 (local.get 0)))
    (i32.add (i31.get_s (local.get $i))
             (i32.add (i31.get_u (local.get $i))
                      (ref.eq (local.get $i)
                              (ref.cast (ref eq) (any.convert_extern (extern.convert_any (local.get $i))))))))
  (func (param i32) (result i32)
    (local $z (ref null $fa))
    (local.set $z (array.new_elem $fa $e (i32.const 0) (i32.const 1)))
    (array.init_elem $fa $e (local.get $z) (i32.const 0) (i32.const 0) (i32.const 1))
    (i32.add (array.len (local.get $z)) (local.get 0)))
  (func (param i32) (result i32)
    (struct.get $s 0
      (block $l (result (ref $s))
        (drop (br_on_cast $l anyref (ref $s) (struct.new $s (local.get 0) (ref.null $s))))
        (unreachable))))
  (func (param i32) (result i32)
    (local $v (ref null $vs))
    (local $q (ref null $va))
    (local $r (ref null $va))
    (local.set $v (struct.new $vs (i32x4.splat (local.get 0))))
    (struct.set $vs 0 (local.get $v)
      (i32x4.add (struct.get $vs 0 (local.get $v)) (v128.const i32x4 1 2 3 4)))
    (local.set $q (array.new $va (struct.get $vs 0 (local.get $v)) (i32.const 3)))
    (local.set $r (array.new_default $va (i32.const 3)))
    (array.set $va (local.get $r) (i32.const 1) (v128.const i32x4 5 6 7 8))
    (array.fill $va (local.get $r) (i32.const 2) (v128.const i32x4 9 10 11 12) (i32.const 1))
    (array.init_data $va $d16 (local.get $r) (i32.const 0) (i32.const 16) (i32.const 1))
    (array.copy $va $va (local.get $q) (i32.const 0) (local.get $r) (i32.const 1) (i32.const 2))
    (i32.add
      (i32.add (i32x4.extract_lane 0 (array.get $va (local.get $q) (i32.const 0)))
               (i32x4.extract_lane 3 (array.get $va (local.get $q) (i32.const 1))))
      (i32.add
        (i32.add (i32x4.extract_lane 1 (array.get $va (local.get $q) (i32.const 2)))
                 (i32x4.extract_lane 2 (array.get $va (local.get $r) (i32.const 0))))
        (i32.add
          (i32x4.extract_lane 1 (array.get $va (array.new_data $va $d16 (i32.const 0) (i32.const 2))
                                                (i32.const 1)))
          (i32x4.extract_lane 2 (array.get $va (array.new_fixed $va 2 (v128.const i32x4 13 14 15 16)
                                                                   (i32x4.splat (local.get 0)))
                                                (i32.const 1)))))))
  (func (param i32) (result i32)
    (local $b (ref null $b1))
    (local $c (ref null $b2))
    (local.set $b (struct.new_default $b1))
    (local.set $c (struct.new_default $b2))
    (struct.set $b1 32 (local.get $b) (i32x4.splat (local.get 0)))
    (struct.set $b2 65 (local.get $c) (i32x4.splat (i32.add (local.get 0) (i32.const 1))))
    (i32.add (i32x4.extract_lane 1 (struct.get $b1 32 (local.get $b)))
             (i32x4.extract_lane 2 (struct.get $b2 65 (local.get $c))))))
)" };

/// The code indices of GcModule's functions under test, past $f0.
inline constexpr auto GcFunctions = std::to_array<uint32_t>({ 1, 2, 3, 4, 5, 6, 7, 8 });

} // namespace isoline::compiler::testing
