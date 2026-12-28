// SPDX-License-Identifier: Apache-2.0
// What the C++ emitters selected for StepInterpreter_test.cpp's integer cases, captured from the tree before any
// integer row became steps (X86_64Steps.captureOldEmissions); included into OldIntegerEmissions.
// clang-format off
    { "i32.const 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #0
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "i32.const 1",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #1
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x1
)text" },
    { "i32.const -1",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #4294967295
  return v3:use #0 #0 #0 #0
constants:
register constants: 0xffffffff
)text" },
    { "i32.const 2147483647",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #2147483647
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x7fffffff
)text" },
    { "i32.const -2147483648",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #2147483648
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x80000000
)text" },
    { "i64.const 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #0
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "i64.const -1",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI32 v3:def #-1
  return v3:use #0 #0 #0 #0
constants:
register constants: 0xffffffffffffffff
)text" },
    { "i64.const 4294967295",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #4294967295
  return v3:use #0 #0 #0 #0
constants:
register constants: 0xffffffff
)text" },
    { "i64.const 4294967296",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v3:def #4294967296
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x100000000
)text" },
    { "i64.const 9223372036854775807",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v3:def #9223372036854775807
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x7fffffffffffffff
)text" },
    { "i64.const 2147483648",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #2147483648
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x80000000
)text" },
    { "i32.sub",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sub32RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.sub",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sub64RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.mul",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Imul32RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.mul",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Imul64RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.and",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  And32RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.and",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  And64RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.or",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Or32RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.or",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Or64RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.xor",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Xor32RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.xor",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Xor64RR v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shl",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shl32RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.shl",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shl64RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shr_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sar32RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.shr_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sar64RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shr_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shr32RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.shr_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shr64RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotl",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Rol32RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotl",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Rol64RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotr",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Ror32RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotr",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Ror64RCl v3:usedef v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.sub 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sub32RI8 v3:usedef #5
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.sub 1000",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sub32RI v3:usedef #1000
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.and -128",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  And32RI8 v3:usedef #-128
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.and -129",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  And32RI v3:usedef #-129
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.or 127",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Or32RI8 v3:usedef #127
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.or 128",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Or32RI v3:usedef #128
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.xor -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Xor32RI8 v3:usedef #-1
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.xor 2147483647",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Xor32RI v3:usedef #2147483647
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.sub 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sub64RI8 v3:usedef #5
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.and -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #-1
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.or 2147483647",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Or64RI v3:usedef #2147483647
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.xor -2147483648",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Xor64RI v3:usedef #-2147483648
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.mul 7",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Imul32RRI v3:def v0:use #7
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.mul -100000",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Imul32RRI v3:def v0:use #-100000
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.mul 1000",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Imul64RRI v3:def v0:use #1000
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shl 3",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shl32RI8 v3:usedef #3
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shl 33",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shl32RI8 v3:usedef #1
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shr_s 31",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sar32RI8 v3:usedef #31
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shr_u 0",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shr32RI8 v3:usedef #0
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.shr_u -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shr32RI8 v3:usedef #31
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotl 3",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Rol32RI8 v3:usedef #3
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotr 37",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Ror32RI8 v3:usedef #5
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.shl 65",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shl64RI8 v3:usedef #1
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.shr_s 63",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Sar64RI8 v3:usedef #63
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.shr_u 1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shr64RI8 v3:usedef #1
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotl 3",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Rol64RI8 v3:usedef #3
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotr 127",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Ror64RI8 v3:usedef #63
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotl 0",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx32RRI v3:def v0:use #0
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotl 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx32RRI v3:def v0:use #27
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotl 37",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx32RRI v3:def v0:use #27
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotr 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx32RRI v3:def v0:use #5
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.rotr -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx32RRI v3:def v0:use #31
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotl 1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx64RRI v3:def v0:use #63
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotl 64",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx64RRI v3:def v0:use #0
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.rotr 63",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Rorx64RRI v3:def v0:use #63
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.add 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+-*1+5 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.add 2147483647",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+-*1+2147483647 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.add -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+-*1+-1 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.add -8",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea64RM v3:def [v0+-*1+-8 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.add 1048576",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea64RM v3:def [v0+-*1+1048576 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.eq 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI8 v0:use #5
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.ne 1000",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI v0:use #1000
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.lt_s -128",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI8 v0:use #-128
  Setcc8R #12 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.gt_u -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI8 v0:use #-1
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.ge_u 128",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI v0:use #128
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.eq 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI8 v0:use #5
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.le_s -2147483648",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v0:use #-2147483648
  Setcc8R #14 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.gt_u 127",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI8 v0:use #127
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.div_u 1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #1
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov64RR v4:def v0:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x1
)text" },
    { "i32.div_u 3",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #3
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Mov32RI v5:def #2863311531
  Mov64RR v6:def v4:use
  Imul64RR v6:usedef v5:use
  Shr64RI8 v6:usedef #33
  return v6:use #0 #0 #0 #0
constants:
register constants: 0x3 0xaaaaaaab
)text" },
    { "i32.div_u 7",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #7
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Imul64RRI v5:def v4:use #613566757
  Shr64RI8 v5:usedef #32
  Add64RR v5:usedef v4:use
  Shr64RI8 v5:usedef #3
  return v5:use #0 #0 #0 #0
constants:
register constants: 0x7
)text" },
    { "i32.div_u 10",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #10
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Mov32RI v5:def #3435973837
  Mov64RR v6:def v4:use
  Imul64RR v6:usedef v5:use
  Shr64RI8 v6:usedef #35
  return v6:use #0 #0 #0 #0
constants:
register constants: 0xa 0xcccccccd
)text" },
    { "i32.div_u 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #16
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov64RR v4:def v0:use
  Shr32RI8 v4:usedef #4
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x10
)text" },
    { "i32.div_u 2147483648",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #2147483648
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov64RR v4:def v0:use
  Shr32RI8 v4:usedef #31
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x80000000
)text" },
    { "i32.div_u -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #4294967295
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Mov32RI v5:def #2147483649
  Mov64RR v6:def v4:use
  Imul64RR v6:usedef v5:use
  Shr64RI8 v6:usedef #63
  return v6:use #0 #0 #0 #0
constants:
register constants: 0xffffffff 0x80000001
)text" },
    { "i32.rem_u 1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #1
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov64RR v4:def v0:use
  And32RI v4:usedef #0
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x1
)text" },
    { "i32.rem_u 3",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #3
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Mov32RI v5:def #2863311531
  Mov64RR v6:def v4:use
  Imul64RR v6:usedef v5:use
  Shr64RI8 v6:usedef #33
  Imul32RRI v7:def v6:use #3
  Sub32RR v4:usedef v7:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x3 0xaaaaaaab
)text" },
    { "i32.rem_u 7",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #7
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Imul64RRI v5:def v4:use #613566757
  Shr64RI8 v5:usedef #32
  Add64RR v5:usedef v4:use
  Shr64RI8 v5:usedef #3
  Imul32RRI v6:def v5:use #7
  Sub32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x7
)text" },
    { "i32.rem_u 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #16
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov64RR v4:def v0:use
  And32RI v4:usedef #15
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x10
)text" },
    { "i32.rem_u -1",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #4294967295
  Test32RR v3:use v3:use
  trap-if #4 #1
  Mov32RR v4:def v0:use
  Mov32RI v5:def #2147483649
  Mov64RR v6:def v4:use
  Imul64RR v6:usedef v5:use
  Shr64RI8 v6:usedef #63
  Imul32RRI v7:def v6:use #-1
  Sub32RR v4:usedef v7:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0xffffffff 0x80000001
)text" },
    { "i32.eq",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.lt_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RR v0:use v1:use
  Setcc8R #2 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.ge_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RR v0:use v1:use
  Setcc8R #13 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.le_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RR v0:use v1:use
  Setcc8R #6 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.ne",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.gt_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v0:use v1:use
  Setcc8R #15 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.lt_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v0:use v1:use
  Setcc8R #2 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.eqz",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v0:use v0:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.eqz",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v0:use v0:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.clz",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lzcnt32RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.ctz",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Tzcnt32RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.popcnt",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Popcnt32RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.clz",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lzcnt64RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.ctz",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Tzcnt64RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.popcnt",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Popcnt64RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.wrap_i64",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.extend_i32_s",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Movsxd64R32 v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.extend_i32_u",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.extend8_s",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Movsx32R8 v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.extend16_s",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Movsx32R16 v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.extend8_s",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Movsx64R8 v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.extend16_s",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Movsx64R16 v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.extend32_s",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Movsxd64R32 v3:def v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.clz baseline",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #63
  Bsr32RR v4:def v0:use
  Cmovcc32RR #4 v4:usedef v3:use
  Xor32RI8 v4:usedef #31
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x3f
)text" },
    { "i32.ctz baseline",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #32
  Bsf32RR v4:def v0:use
  Cmovcc32RR #4 v4:usedef v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x20
)text" },
    { "i32.popcnt baseline",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v3:def v0:use
  Shr32RI8 v3:usedef #1
  And32RI v3:usedef #1431655765
  Mov32RR v4:def v0:use
  Sub32RR v4:usedef v3:use
  Mov64RR v5:def v4:use
  Shr32RI8 v5:usedef #2
  And32RI v5:usedef #858993459
  And32RI v4:usedef #858993459
  Add32RR v4:usedef v5:use
  Mov64RR v6:def v4:use
  Shr32RI8 v6:usedef #4
  Add32RR v4:usedef v6:use
  And32RI v4:usedef #252645135
  Imul32RRI v7:def v4:use #16843009
  Shr32RI8 v7:usedef #24
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.clz baseline",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #127
  Bsr64RR v4:def v0:use
  Cmovcc64RR #4 v4:usedef v3:use
  Xor64RI8 v4:usedef #63
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x7f
)text" },
    { "i64.ctz baseline",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #64
  Bsf64RR v4:def v0:use
  Cmovcc64RR #4 v4:usedef v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x40
)text" },
    { "i64.popcnt baseline",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Shr64RI8 v3:usedef #1
  Mov64RI v4:def #6148914691236517205
  And64RR v3:usedef v4:use
  Mov64RR v5:def v0:use
  Sub64RR v5:usedef v3:use
  Mov64RR v6:def v5:use
  Shr64RI8 v6:usedef #2
  Mov64RI v7:def #3689348814741910323
  And64RR v6:usedef v7:use
  Mov64RI v8:def #3689348814741910323
  And64RR v5:usedef v8:use
  Add64RR v5:usedef v6:use
  Mov64RR v9:def v5:use
  Shr64RI8 v9:usedef #4
  Add64RR v5:usedef v9:use
  Mov64RI v10:def #1085102592571150095
  And64RR v5:usedef v10:use
  Mov64RI v12:def #72340172838076673
  Mov64RR v11:def v5:use
  Imul64RR v11:usedef v12:use
  Shr64RI8 v11:usedef #56
  return v11:use #0 #0 #0 #0
constants:
register constants: 0x5555555555555555 0x3333333333333333 0x3333333333333333 0xf0f0f0f0f0f0f0f 0x101010101010101
)text" },
    { "i32.div_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v1:use v1:use
  trap-if #4 #1
  Cmp32RI v0:use #-2147483648
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Cmp32RI8 v1:use #-1
  Setcc8R #4 v5:def
  Movzx32R8 v6:def v5:use
  Mov64RR v7:def v4:use
  And32RR v7:usedef v6:use
  Test32RR v7:use v7:use
  trap-if #5 #2
  Test32RR v1:use v1:use
  trap-if #4 #1
  Mov32RR v8:def v0:use
  Xor32RI v8:usedef #2147483648
  Mov32RR v9:def v1:use
  Add32RI8 v9:usedef #1
  Or32RR v8:usedef v9:use
  trap-if #4 #2
  Mov32RR v10:def v0:use
  Cdq v10:use v11:def
  Idiv32R v1:use v10:usedef v11:usedef
  return v10:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32.div_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v1:use v1:use
  trap-if #4 #1
  Test32RR v1:use v1:use
  trap-if #4 #1
  Mov32RR v3:def v0:use
  Mov32RI v4:def #0
  Div32R v1:use v3:usedef v4:usedef
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "i32.rem_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v1:use v1:use
  trap-if #4 #1
  Test32RR v1:use v1:use
  trap-if #4 #1
  Mov32RR v3:def v1:use
  Mov32RI v4:def #1
  Cmp32RI8 v1:use #-1
  Cmovcc32RR #4 v3:usedef v4:use
  Mov32RR v5:def v0:use
  Cdq v5:use v6:def
  Idiv32R v3:use v5:usedef v6:usedef
  return v6:use #0 #0 #0 #0
constants:
register constants: 0x1
)text" },
    { "i32.rem_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v1:use v1:use
  trap-if #4 #1
  Test32RR v1:use v1:use
  trap-if #4 #1
  Mov32RR v3:def v0:use
  Mov32RI v4:def #0
  Div32R v1:use v3:usedef v4:usedef
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "i64.div_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RI v3:def #-9223372036854775808
  Cmp64RR v0:use v3:use
  Setcc8R #4 v4:def
  Movzx32R8 v5:def v4:use
  Cmp64RI8 v1:use #-1
  Setcc8R #4 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RR v8:def v5:use
  And32RR v8:usedef v7:use
  Test32RR v8:use v8:use
  trap-if #5 #2
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RR v9:def v0:use
  Mov64RI v10:def #-9223372036854775808
  Xor64RR v9:usedef v10:use
  Mov64RR v11:def v1:use
  Add64RI8 v11:usedef #1
  Or64RR v9:usedef v11:use
  trap-if #4 #2
  Mov64RR v12:def v0:use
  Cqo v12:use v13:def
  Idiv64R v1:use v12:usedef v13:usedef
  return v12:use #0 #0 #0 #0
constants:
register constants: 0x8000000000000000 0x8000000000000000
)text" },
    { "i64.div_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v1:use v1:use
  trap-if #4 #1
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RR v3:def v0:use
  Mov32RI v4:def #0
  Div64R v1:use v3:usedef v4:usedef
  return v3:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "i64.rem_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v1:use v1:use
  trap-if #4 #1
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RR v3:def v1:use
  Mov32RI v4:def #1
  Cmp64RI8 v1:use #-1
  Cmovcc64RR #4 v3:usedef v4:use
  Mov64RR v5:def v0:use
  Cqo v5:use v6:def
  Idiv64R v3:use v5:usedef v6:usedef
  return v6:use #0 #0 #0 #0
constants:
register constants: 0x1
)text" },
    { "i64.rem_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v1:use v1:use
  trap-if #4 #1
  Test64RR v1:use v1:use
  trap-if #4 #1
  Mov64RR v3:def v0:use
  Mov32RI v4:def #0
  Div64R v1:use v3:usedef v4:usedef
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "i32 (a + b) + 5",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+v1*1+5 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64 (a + b) + -3",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea64RM v3:def [v0+v1*1+-3 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32 a + (b << 2)",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+v1*4+0 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32 (b << 3) + a",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+v1*8+0 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64 a + (b << 1)",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea64RM v3:def [v0+v1*2+0 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32 a & ~b",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Andn32RRR v3:def v1:use v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32 ~a & b",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Andn32RRR v3:def v0:use v1:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64 a & ~b",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Andn64RRR v3:def v1:use v0:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i32 a + load b",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+4 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RR v9:def v0:use
  Add32RM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "i32 a - load b",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RR v9:def v0:use
  Sub32RM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "i32 a * load b",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RR v9:def v0:use
  Imul32RM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "i32 a xor load b",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RR v9:def v0:use
  Xor32RM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "select 0x7f",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v1:use
  Mov64RR v5:def v0:use
  Test32RR v2:use v2:use
  Cmovcc64RR #5 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "select 0x7e",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v1:use
  Mov64RR v5:def v0:use
  Test32RR v2:use v2:use
  Cmovcc64RR #5 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "select 0x7d",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v1:use
  MovqRX v5:def v0:use
  Test32RR v2:use v2:use
  Cmovcc64RR #5 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { "select 0x7c",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v1:use
  MovqRX v5:def v0:use
  Test32RR v2:use v2:use
  Cmovcc64RR #5 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { "select i32 by lt_u",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v1:use
  Mov64RR v4:def v0:use
  Cmp32RR v0:use v1:use
  Cmovcc64RR #2 v3:usedef v4:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "select i64 by eq 5",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v1:use
  Mov64RR v4:def v0:use
  Cmp64RI8 v0:use #5
  Cmovcc64RR #4 v3:usedef v4:use
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "select f64 by eqz",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v1:use
  MovqRX v5:def v0:use
  Test32RR v2:use v2:use
  Cmovcc64RR #4 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
// clang-format on
    { "select v128 legacy",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v2:use v2:use
  Setcc8R #5 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  MovapsRR v8:def v7:use
  PandRR v8:usedef v0:use
  MovapsRR v9:def v7:use
  PandnRR v9:usedef v1:use
  MovapsRR v10:def v8:use
  PorRR v10:usedef v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "select v128 by lt_u 5 legacy",
      R"text(B0:
  entry #1 #2 #8
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI8 v2:use #5
  Setcc8R #2 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  MovapsRR v8:def v7:use
  PandRR v8:usedef v0:use
  MovapsRR v9:def v7:use
  PandnRR v9:usedef v1:use
  MovapsRR v10:def v8:use
  PorRR v10:usedef v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "select v128 vex",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v2:use v2:use
  Setcc8R #5 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  MovapsRR v8:def v7:use
  PandRR v8:usedef v0:use
  MovapsRR v9:def v7:use
  PandnRR v9:usedef v1:use
  MovapsRR v10:def v8:use
  PorRR v10:usedef v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "select v128 by lt_u 5 vex",
      R"text(B0:
  entry #1 #2 #8
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI8 v2:use #5
  Setcc8R #2 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  MovapsRR v8:def v7:use
  PandRR v8:usedef v0:use
  MovapsRR v9:def v7:use
  PandnRR v9:usedef v1:use
  MovapsRR v10:def v8:use
  PorRR v10:usedef v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "i64 a and load b",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RR v9:def v0:use
  And64RM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "i64.add128",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Mov64RR v4:def v1:use
  Add64RR v3:usedef v1:use
  Adc64RR v4:usedef v0:use
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.sub128",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Mov64RR v4:def v1:use
  Sub64RR v3:usedef v1:use
  Sbb64RR v4:usedef v0:use
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.add128 high 5",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Mov64RR v4:def v1:use
  Add64RR v3:usedef v1:use
  Adc64RI8 v4:usedef #5
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.sub128 high -128",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Mov64RR v4:def v1:use
  Sub64RR v3:usedef v1:use
  Sbb64RI8 v4:usedef #-128
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.mul_wide_s",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Imul64R v1:use v3:usedef v4:def
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.mul_wide_u",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def v0:use
  Mul64R v1:use v3:usedef v4:def
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "i64.mul_wide_u mulx",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mulx64RRR v4:def v3:def v1:use v0:use
  Mov64RR v5:def v3:use
  Xor64RR v5:usedef v4:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    // The AVX tier's selects of V128s, not captured: select's C++ emitter was gone before this tier was tested.
    // Derived from vectorSelect()'s VEX branch at 1865b20d5^ (each three-address step its VexFormTable form, def
    // left right, one register each), and equal to the legacy entries with each copy and two-address form so
    // replaced.
    { "select v128 avx",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test32RR v2:use v2:use
  Setcc8R #5 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  VpandRRR v8:def v7:use v0:use
  VpandnRRR v9:def v7:use v1:use
  VporRRR v10:def v8:use v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "select v128 by lt_u 5 avx",
      R"text(B0:
  entry #1 #2 #8
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp32RI8 v2:use #5
  Setcc8R #2 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  VpandRRR v8:def v7:use v0:use
  VpandnRRR v9:def v7:use v1:use
  VporRRR v10:def v8:use v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
