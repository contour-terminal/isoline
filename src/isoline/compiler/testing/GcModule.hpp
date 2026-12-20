// SPDX-License-Identifier: Apache-2.0
#pragma once

// The garbage-collection module both backends' GC suites select and run (P20b Tasks 23 and 24): every GC
// instruction in functions that each take an i32 and return one. Test support, linked into no shipped binary.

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
  (data $d "\01\00\00\00\02\00\00\00\03\00\00\00")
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
        (unreachable)))))
)" };

/// The code indices of GcModule's functions under test, past $f0.
inline constexpr auto GcFunctions = std::to_array<uint32_t>({ 1, 2, 3, 4, 5, 6 });

} // namespace isoline::compiler::testing
