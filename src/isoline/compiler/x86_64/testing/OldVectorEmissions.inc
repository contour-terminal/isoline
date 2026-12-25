    { R"name(constant SSE2 production (module (func (result v128) (v128.const i64x2 0 0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #0 #0
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant SSE2 production (module (func (result v128) (v128.const i64x2 -1 -1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #-1 #-1
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant SSE2 production (module (func (result v128) (v128.const i32x4 1 2 3 4))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #8589934593 #17179869187
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant SSE2 production (module (func (result v128) (local v128) (local.set 0 (v128.const i32x4 1 2 3 4))
            (i32x4.add (local.get 0) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #8589934593 #17179869187
  MovapsRR v2:def v1:use
  PadddRM v2:usedef k1.0
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX2 production (module (func (result v128) (v128.const i64x2 0 0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #0 #0
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX2 production (module (func (result v128) (v128.const i64x2 -1 -1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #-1 #-1
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX2 production (module (func (result v128) (v128.const i32x4 1 2 3 4))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #8589934593 #17179869187
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX2 production (module (func (result v128) (local v128) (local.set 0 (v128.const i32x4 1 2 3 4))
            (i32x4.add (local.get 0) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #8589934593 #17179869187
  VpadddRRM v2:def v1:use k1.0
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX-512 full production (module (func (result v128) (v128.const i64x2 0 0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #0 #0
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX-512 full production (module (func (result v128) (v128.const i64x2 -1 -1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #-1 #-1
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX-512 full production (module (func (result v128) (v128.const i32x4 1 2 3 4))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #8589934593 #17179869187
  return #0 #0 v1:use #0 #0
constants:
register constants:
)text" },
    { R"name(constant AVX-512 full production (module (func (result v128) (local v128) (local.set 0 (v128.const i32x4 1 2 3 4))
            (i32x4.add (local.get 0) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v1:def #8589934593 #17179869187
  VpadddRRM v2:def v1:use k1.0
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(swizzle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.swizzle (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  PshufdRRI v4:def v0:use #238
  MovqRX v5:def v4:use
  MovqRX v6:def v1:use
  PshufdRRI v7:def v1:use #238
  MovqRX v8:def v7:use
  Mov64RR v9:def p0.15:use
  Mov64RR v10:def p0.14:use
  call-stub #24 v9:use v10:use v3:use v5:use v6:use #0 ? v11:def v12:def
  Test64RR v11:use v11:use
  trap-if-pending #5
  Mov64RR v13:def p0.15:use
  Mov64RR v14:def p0.14:use
  call-stub #24 v13:use v14:use v3:use v5:use v8:use #0 ? v15:def v16:def
  Test64RR v15:use v15:use
  trap-if-pending #5
  MovqXR v17:def v12:use
  MovqXR v18:def v16:use
  MovapsRR v19:def v17:use
  PunpcklqdqRR v19:usedef v18:use
  return #0 #0 v19:use #0 #0
constants:
register constants:
)text" },
    { R"name(swizzle SSE2 deterministic (module (func (param v128 v128) (result v128) (i8x16.relaxed_swizzle (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  PshufdRRI v4:def v0:use #238
  MovqRX v5:def v4:use
  MovqRX v6:def v1:use
  PshufdRRI v7:def v1:use #238
  MovqRX v8:def v7:use
  Mov64RR v9:def p0.15:use
  Mov64RR v10:def p0.14:use
  call-stub #24 v9:use v10:use v3:use v5:use v6:use #0 ? v11:def v12:def
  Test64RR v11:use v11:use
  trap-if-pending #5
  Mov64RR v13:def p0.15:use
  Mov64RR v14:def p0.14:use
  call-stub #24 v13:use v14:use v3:use v5:use v8:use #0 ? v15:def v16:def
  Test64RR v15:use v15:use
  trap-if-pending #5
  MovqXR v17:def v12:use
  MovqXR v18:def v16:use
  MovapsRR v19:def v17:use
  PunpcklqdqRR v19:usedef v18:use
  return #0 #0 v19:use #0 #0
constants:
register constants:
)text" },
    { R"name(swizzle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.relaxed_swizzle (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  PshufdRRI v4:def v0:use #238
  MovqRX v5:def v4:use
  MovqRX v6:def v1:use
  PshufdRRI v7:def v1:use #238
  MovqRX v8:def v7:use
  Mov64RR v9:def p0.15:use
  Mov64RR v10:def p0.14:use
  call-stub #24 v9:use v10:use v3:use v5:use v6:use #0 ? v11:def v12:def
  Test64RR v11:use v11:use
  trap-if-pending #5
  Mov64RR v13:def p0.15:use
  Mov64RR v14:def p0.14:use
  call-stub #24 v13:use v14:use v3:use v5:use v8:use #0 ? v15:def v16:def
  Test64RR v15:use v15:use
  trap-if-pending #5
  MovqXR v17:def v12:use
  MovqXR v18:def v16:use
  MovapsRR v19:def v17:use
  PunpcklqdqRR v19:usedef v18:use
  return #0 #0 v19:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovapsRR v3:def v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 16 17 18 19 16 17 18 19 20 21 22 23 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufdRRI v3:def v1:use #64
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 19 20 21 18 19 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshuflwRRI v3:def v1:use #101
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 28 29 28 29 24 25 28 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufhwRRI v3:def v1:use #138
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklbwRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklbwRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 0 17 1 18 2 19 3 20 4 21 5 22 6 23 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklbwRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklwdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklwdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 0 1 18 19 2 3 20 21 4 5 22 23 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklwdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckldqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckldqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckldqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckldqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckldqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckldqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 0 1 2 3 20 21 22 23 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckldqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpcklqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklqdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklqdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 17 18 19 20 21 22 23 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpcklqdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhbwRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhbwRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhbwRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 25 9 26 10 27 11 28 12 29 13 30 14 31 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhbwRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhwdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhwdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhwdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 8 9 26 27 10 11 28 29 12 13 30 31 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhwdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 8 9 10 11 28 29 30 31 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  PunpckhqdqRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhqdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhqdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 25 26 27 28 29 30 31 8 9 10 11 12 13 14 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpunpckhqdqRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovssRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovssRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovssRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovssRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovssRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovssRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 22 23 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovssRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovsdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovsdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovsdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  MovsdRR v3:usedef v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovsdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovsdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 24 25 26 27 28 29 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmovsdRRR v3:def v1:use v0:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  ShufpsRRI v3:usedef v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  ShufpsRRI v3:usedef v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  ShufpsRRI v3:usedef v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v1:use
  ShufpsRRI v3:usedef v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VshufpsRRRI v3:def v1:use v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VshufpsRRRI v3:def v1:use v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 20 21 22 23 16 17 18 19 8 9 10 11 0 1 2 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VshufpsRRRI v3:def v1:use v0:use #33
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #0
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #1
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #1
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #2
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #3
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #4
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #4
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #5
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #5
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #6
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #6
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #7
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #7
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #0
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PalignrRRI v3:usedef v1:use #1
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PalignrRRI v3:usedef v1:use #1
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PalignrRRI v3:usedef v1:use #1
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpalignrRRRI v3:def v0:use v1:use #1
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpalignrRRRI v3:def v0:use v1:use #1
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpalignrRRRI v3:def v0:use v1:use #1
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v3:def v1:use #2
  MovapsRR v4:def v0:use
  PinsrwRRI v4:usedef v3:use #2
  PextrwRRI v5:def v1:use #4
  MovapsRR v6:def v4:use
  PinsrwRRI v6:usedef v5:use #4
  PextrwRRI v7:def v1:use #7
  MovapsRR v8:def v6:use
  PinsrwRRI v8:usedef v7:use #7
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PblendwRRI v3:usedef v1:use #148
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PblendwRRI v3:usedef v1:use #148
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpblendwRRRI v3:def v0:use v1:use #148
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpblendwRRRI v3:def v0:use v1:use #148
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 1 2 3 20 21 6 7 24 25 10 11 12 13 30 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpblendwRRRI v3:def v0:use v1:use #148
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #3
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #2
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #7
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #7
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #7
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #7
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #3
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #4
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #2
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #2
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #3
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #2165675162623481110 #2240264927829366285
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX alone production (module (func (param v128 v128) (result v128) (i8x16.shuffle 22 21 15 15 22 6 14 30 13 22 9 26 21 5 23 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #3
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #2
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  VpinsrwRRRI v6:def v0:use v3:use #0
  PextrwRRI v8:def v0:use #7
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #7
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  VpinsrwRRRI v10:def v6:use v7:use #1
  PextrwRRI v12:def v1:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  VpinsrwRRRI v14:def v10:use v11:use #2
  PextrwRRI v16:def v0:use #7
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #7
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  VpinsrwRRRI v18:def v14:use v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #3
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  VpinsrwRRRI v22:def v18:use v19:use #4
  PextrwRRI v24:def v0:use #4
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  VpinsrwRRRI v26:def v22:use v23:use #5
  PextrwRRI v28:def v1:use #2
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #2
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  VpinsrwRRRI v30:def v26:use v27:use #6
  PextrwRRI v32:def v1:use #3
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  VpinsrwRRRI v34:def v30:use v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #4
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #4
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #2
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #1
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #0
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #7
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #4
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #7
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #1
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #6
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #1
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #1157994672933832728 #1372474319011581447
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX alone production (module (func (param v128 v128) (result v128) (i8x16.shuffle 24 8 4 12 5 6 18 16 7 14 8 24 31 2 12 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #4
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #4
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  VpinsrwRRRI v6:def v0:use v3:use #0
  PextrwRRI v8:def v0:use #2
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  VpinsrwRRRI v10:def v6:use v7:use #1
  PextrwRRI v12:def v0:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  VpinsrwRRRI v14:def v10:use v11:use #2
  PextrwRRI v16:def v1:use #1
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #0
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  VpinsrwRRRI v18:def v14:use v15:use #3
  PextrwRRI v20:def v0:use #3
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #7
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  VpinsrwRRRI v22:def v18:use v19:use #4
  PextrwRRI v24:def v0:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #4
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  VpinsrwRRRI v26:def v22:use v23:use #5
  PextrwRRI v28:def v1:use #7
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #1
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  VpinsrwRRRI v30:def v26:use v27:use #6
  PextrwRRI v32:def v0:use #6
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #1
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  VpinsrwRRRI v34:def v30:use v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #5
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #5
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #2
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #7
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #5
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #3
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #5
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #0
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #3
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #1
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #7
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #1012471100942519054 #1014161007047280410
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX alone production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 11 7 29 26 5 13 14 26 7 27 10 16 6 19 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #5
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  VpinsrwRRRI v6:def v0:use v3:use #0
  PextrwRRI v8:def v0:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  VpinsrwRRRI v10:def v6:use v7:use #1
  PextrwRRI v12:def v1:use #5
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #2
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  VpinsrwRRRI v14:def v10:use v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #7
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  VpinsrwRRRI v18:def v14:use v15:use #3
  PextrwRRI v20:def v1:use #5
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #3
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  VpinsrwRRRI v22:def v18:use v19:use #4
  PextrwRRI v24:def v1:use #5
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  VpinsrwRRRI v26:def v22:use v23:use #5
  PextrwRRI v28:def v1:use #0
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #3
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  VpinsrwRRRI v30:def v26:use v27:use #6
  PextrwRRI v32:def v1:use #1
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #7
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  VpinsrwRRRI v34:def v30:use v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #0
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #4
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #3
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #7
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #3
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #2
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #7
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #3
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #7
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #0
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #3
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #3
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #5
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #1447360844782964750 #1947533133960650253
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX alone production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 16 25 23 5 15 22 20 13 30 7 30 17 7 7 27 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #0
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  VpinsrwRRRI v6:def v0:use v3:use #0
  PextrwRRI v8:def v1:use #4
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #3
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  VpinsrwRRRI v10:def v6:use v7:use #1
  PextrwRRI v12:def v0:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #7
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  VpinsrwRRRI v14:def v10:use v11:use #2
  PextrwRRI v16:def v1:use #3
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #2
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  VpinsrwRRRI v18:def v14:use v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #7
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  VpinsrwRRRI v22:def v18:use v19:use #4
  PextrwRRI v24:def v0:use #3
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #7
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  VpinsrwRRRI v26:def v22:use v23:use #5
  PextrwRRI v28:def v1:use #0
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #3
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  VpinsrwRRRI v30:def v26:use v27:use #6
  PextrwRRI v32:def v0:use #3
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #5
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  VpinsrwRRRI v34:def v30:use v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #7
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #4
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #4
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v11:def v0:use #4
  MovapsRR v12:def v10:use
  PinsrwRRI v12:usedef v11:use #2
  PextrwRRI v14:def v1:use #0
  Movzx32R8 v13:def v14:use
  PextrwRRI v15:def v0:use #4
  And32RI v15:usedef #65280
  Or32RR v13:usedef v15:use
  MovapsRR v16:def v12:use
  PinsrwRRI v16:usedef v13:use #3
  PextrwRRI v17:def v1:use #6
  MovapsRR v18:def v16:use
  PinsrwRRI v18:usedef v17:use #4
  PextrwRRI v20:def v0:use #7
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #5
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #5
  PextrwRRI v24:def v0:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #6
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #6
  PextrwRRI v28:def v1:use #6
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #7
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #7
  return #0 #0 v30:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 24 8 13 8 9 16 9 28 29 14 11 8 13 28 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #653031876151744543 #2241681042720038172
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #1
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #6
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #4
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #7
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #4
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #6
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #5
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #0
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #5
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #1
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #5
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #6
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 2 29 9 15 12 13 25 13 12 26 16 27 2 27 12 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #1805112284362375694 #872293268083837965
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #4
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #6
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v7:def v1:use #2
  MovapsRR v8:def v6:use
  PinsrwRRI v8:usedef v7:use #1
  PextrwRRI v10:def v0:use #2
  Shr32RI8 v10:usedef #8
  Movzx32R8 v9:def v10:use
  PextrwRRI v11:def v1:use #6
  And32RI v11:usedef #65280
  Or32RR v9:usedef v11:use
  MovapsRR v12:def v8:use
  PinsrwRRI v12:usedef v9:use #2
  PextrwRRI v14:def v0:use #7
  Movzx32R8 v13:def v14:use
  PextrwRRI v15:def v0:use #0
  Shl32RI8 v15:usedef #8
  Or32RR v13:usedef v15:use
  MovapsRR v16:def v12:use
  PinsrwRRI v16:usedef v13:use #3
  PextrwRRI v18:def v1:use #7
  Movzx32R8 v17:def v18:use
  PextrwRRI v19:def v1:use #3
  Shl32RI8 v19:usedef #8
  Or32RR v17:usedef v19:use
  MovapsRR v20:def v16:use
  PinsrwRRI v20:usedef v17:use #4
  PextrwRRI v22:def v1:use #4
  Movzx32R8 v21:def v22:use
  PextrwRRI v23:def v1:use #2
  Shl32RI8 v23:usedef #8
  Or32RR v21:usedef v23:use
  MovapsRR v24:def v20:use
  PinsrwRRI v24:usedef v21:use #5
  PextrwRRI v26:def v0:use #1
  Shr32RI8 v26:usedef #8
  Movzx32R8 v25:def v26:use
  PextrwRRI v27:def v1:use #6
  Shl32RI8 v27:usedef #8
  Or32RR v25:usedef v27:use
  MovapsRR v28:def v24:use
  PinsrwRRI v28:usedef v25:use #6
  PextrwRRI v30:def v1:use #6
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v0:use #1
  Shl32RI8 v31:usedef #8
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 28 20 21 5 29 14 0 30 22 24 20 3 28 28 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #3972557339630617 #152027286971356702
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #3
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #6
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #1
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #2
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #1
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #6
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #4
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #1
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #3
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #0
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #2
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #5
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #3
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #3
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #1
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  MovapsRR v4:def v1:use
  PshufbRM v4:usedef k1.1
  MovapsRR v5:def v3:use
  PorRR v5:usedef v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  VpshufbRRM v4:def v1:use k1.1
  VporRRR v5:def v3:use v4:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 7 29 3 20 2 13 24 18 12 22 17 21 26 23 6 2 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #1303806394700602631 #145829438726149644
  VmovapsRR v4:def v3:use
  Vpermi2bRRR v4:usedef v0:use v1:use
  return #0 #0 v4:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 24 4 8 10 11 16 26 24 12 13 15 8 17 12 22 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #5
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #4
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #2
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #4
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v11:def v0:use #5
  MovapsRR v12:def v10:use
  PinsrwRRI v12:usedef v11:use #2
  PextrwRRI v14:def v1:use #0
  Movzx32R8 v13:def v14:use
  PextrwRRI v15:def v1:use #5
  Shl32RI8 v15:usedef #8
  Or32RR v13:usedef v15:use
  MovapsRR v16:def v12:use
  PinsrwRRI v16:usedef v13:use #3
  PextrwRRI v18:def v1:use #4
  Movzx32R8 v17:def v18:use
  PextrwRRI v19:def v0:use #6
  Shl32RI8 v19:usedef #8
  Or32RR v17:usedef v19:use
  MovapsRR v20:def v16:use
  PinsrwRRI v20:usedef v17:use #4
  PextrwRRI v22:def v0:use #6
  Shr32RI8 v22:usedef #8
  Movzx32R8 v21:def v22:use
  PextrwRRI v23:def v0:use #7
  And32RI v23:usedef #65280
  Or32RR v21:usedef v23:use
  MovapsRR v24:def v20:use
  PinsrwRRI v24:usedef v21:use #5
  PextrwRRI v26:def v0:use #4
  Movzx32R8 v25:def v26:use
  PextrwRRI v27:def v1:use #0
  And32RI v27:usedef #65280
  Or32RR v25:usedef v27:use
  MovapsRR v28:def v24:use
  PinsrwRRI v28:usedef v25:use #6
  PextrwRRI v30:def v0:use #6
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v1:use #3
  Shl32RI8 v31:usedef #8
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 12 25 23 19 11 30 13 29 22 2 15 23 16 18 13 19 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #6
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #4
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #1
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #5
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #7
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #6
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #3
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #1
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #7
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #3
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #0
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #1
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #6
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #1
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 26 9 13 16 17 12 13 23 6 8 10 21 17 4 14 30 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #5
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #4
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #6
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #0
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #0
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #3
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #4
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #5
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #2
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #0
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #2
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #7
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 0 7 2 0 31 14 24 28 27 6 6 14 31 3 2 25 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #0
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #3
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #1
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #0
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #7
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #7
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #4
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #6
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #5
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #3
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #3
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #7
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #7
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #1
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #1
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #4
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 28 10 1 22 25 7 9 20 12 30 22 12 20 17 9 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #6
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #5
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #0
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #3
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #4
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #3
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #4
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #2
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #7
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #3
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #6
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #2
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #0
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #4
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 31 26 9 8 6 26 25 14 21 9 14 20 18 19 14 21 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #7
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #5
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #4
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #4
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #5
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #4
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #7
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #2
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #4
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #7
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #2
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v27:def v1:use #1
  MovapsRR v28:def v26:use
  PinsrwRRI v28:usedef v27:use #6
  PextrwRRI v30:def v0:use #7
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v1:use #2
  And32RI v31:usedef #65280
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 21 13 24 21 11 8 2 15 21 16 14 0 8 8 0 0 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #2
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #6
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #4
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #2
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #5
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #4
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #1
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #7
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #2
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #0
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #7
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #0
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #4
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #4
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #0
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #0
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 29 29 13 20 0 23 22 5 21 24 20 0 1 14 17 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #4
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #6
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #6
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #2
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #0
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #3
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #3
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #2
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #2
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #2
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v27:def v0:use #0
  MovapsRR v28:def v26:use
  PinsrwRRI v28:usedef v27:use #6
  PextrwRRI v30:def v0:use #7
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v1:use #0
  And32RI v31:usedef #65280
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 19 28 4 4 30 9 31 17 8 7 21 30 15 19 18 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #1
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #6
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #2
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #2
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #7
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #4
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #7
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #0
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #4
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #3
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #2
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #7
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #7
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #1
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #1
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 12 11 28 15 23 11 24 13 8 13 8 20 31 15 24 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #1
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #6
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #5
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #6
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #7
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #3
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #5
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #4
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #4
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #6
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #4
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #2
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #7
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #7
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #4
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 12 13 0 16 1 29 6 27 29 6 16 3 14 27 2 29 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v3:def v0:use #6
  MovapsRR v4:def v0:use
  PinsrwRRI v4:usedef v3:use #0
  PextrwRRI v6:def v0:use #0
  Movzx32R8 v5:def v6:use
  PextrwRRI v7:def v1:use #0
  Shl32RI8 v7:usedef #8
  Or32RR v5:usedef v7:use
  MovapsRR v8:def v4:use
  PinsrwRRI v8:usedef v5:use #1
  PextrwRRI v10:def v0:use #0
  Shr32RI8 v10:usedef #8
  Movzx32R8 v9:def v10:use
  PextrwRRI v11:def v1:use #6
  And32RI v11:usedef #65280
  Or32RR v9:usedef v11:use
  MovapsRR v12:def v8:use
  PinsrwRRI v12:usedef v9:use #2
  PextrwRRI v14:def v0:use #3
  Movzx32R8 v13:def v14:use
  PextrwRRI v15:def v1:use #5
  And32RI v15:usedef #65280
  Or32RR v13:usedef v15:use
  MovapsRR v16:def v12:use
  PinsrwRRI v16:usedef v13:use #3
  PextrwRRI v18:def v1:use #6
  Shr32RI8 v18:usedef #8
  Movzx32R8 v17:def v18:use
  PextrwRRI v19:def v0:use #3
  Shl32RI8 v19:usedef #8
  Or32RR v17:usedef v19:use
  MovapsRR v20:def v16:use
  PinsrwRRI v20:usedef v17:use #4
  PextrwRRI v22:def v1:use #0
  Movzx32R8 v21:def v22:use
  PextrwRRI v23:def v0:use #1
  And32RI v23:usedef #65280
  Or32RR v21:usedef v23:use
  MovapsRR v24:def v20:use
  PinsrwRRI v24:usedef v21:use #5
  PextrwRRI v26:def v0:use #7
  Movzx32R8 v25:def v26:use
  PextrwRRI v27:def v1:use #5
  And32RI v27:usedef #65280
  Or32RR v25:usedef v27:use
  MovapsRR v28:def v24:use
  PinsrwRRI v28:usedef v25:use #6
  PextrwRRI v30:def v0:use #1
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v1:use #6
  And32RI v31:usedef #65280
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 19 18 12 0 21 22 14 22 22 11 2 11 29 16 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v3:def v1:use #1
  MovapsRR v4:def v0:use
  PinsrwRRI v4:usedef v3:use #0
  PextrwRRI v6:def v1:use #1
  Movzx32R8 v5:def v6:use
  PextrwRRI v7:def v0:use #6
  Shl32RI8 v7:usedef #8
  Or32RR v5:usedef v7:use
  MovapsRR v8:def v4:use
  PinsrwRRI v8:usedef v5:use #1
  PextrwRRI v10:def v0:use #0
  Movzx32R8 v9:def v10:use
  PextrwRRI v11:def v1:use #2
  And32RI v11:usedef #65280
  Or32RR v9:usedef v11:use
  MovapsRR v12:def v8:use
  PinsrwRRI v12:usedef v9:use #2
  PextrwRRI v14:def v1:use #3
  Movzx32R8 v13:def v14:use
  PextrwRRI v15:def v0:use #7
  Shl32RI8 v15:usedef #8
  Or32RR v13:usedef v15:use
  MovapsRR v16:def v12:use
  PinsrwRRI v16:usedef v13:use #3
  PextrwRRI v18:def v1:use #3
  Movzx32R8 v17:def v18:use
  PextrwRRI v19:def v1:use #3
  Shl32RI8 v19:usedef #8
  Or32RR v17:usedef v19:use
  MovapsRR v20:def v16:use
  PinsrwRRI v20:usedef v17:use #4
  PextrwRRI v22:def v0:use #5
  Shr32RI8 v22:usedef #8
  Movzx32R8 v21:def v22:use
  PextrwRRI v23:def v0:use #1
  Shl32RI8 v23:usedef #8
  Or32RR v21:usedef v23:use
  MovapsRR v24:def v20:use
  PinsrwRRI v24:usedef v21:use #5
  PextrwRRI v26:def v0:use #5
  Shr32RI8 v26:usedef #8
  Movzx32R8 v25:def v26:use
  PextrwRRI v27:def v1:use #6
  And32RI v27:usedef #65280
  Or32RR v25:usedef v27:use
  MovapsRR v28:def v24:use
  PinsrwRRI v28:usedef v25:use #6
  PextrwRRI v30:def v1:use #0
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v0:use #1
  And32RI v31:usedef #65280
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 31 6 25 24 2 11 17 0 22 24 26 20 14 25 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #1
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #7
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #3
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #4
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #4
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #1
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #5
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #0
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #0
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #3
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #2
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #7
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #4
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #1
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 21 20 23 5 21 10 23 11 15 15 7 4 12 4 4 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #2
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #2
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #2
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #5
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #3
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #5
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #7
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #7
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #3
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #2
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #6
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #2
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #2
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 5 15 31 22 30 4 14 24 1 19 5 22 18 23 26 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #2
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #7
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #7
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #7
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #2
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #7
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #4
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #0
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #1
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #2
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #3
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #1
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #3
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #5
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 19 19 22 14 16 18 16 18 24 25 7 27 25 28 7 21 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #1
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #1
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v1:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #3
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #7
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #0
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #1
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #0
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #1
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #5
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #5
  PextrwRRI v24:def v1:use #4
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #6
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #6
  PextrwRRI v28:def v0:use #3
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #2
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #7
  return #0 #0 v30:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 1 24 7 13 26 10 28 6 13 19 23 12 11 29 25 3 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #0
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #4
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #5
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #5
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #6
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #3
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #1
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #3
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #6
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #5
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #6
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #4
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #1
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 16 3 6 11 20 8 8 10 15 8 8 8 11 4 17 24 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #0
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #1
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #3
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #5
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #2
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #4
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #4
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #5
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #7
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #4
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #4
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #5
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #2
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #0
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #4
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 12 18 14 27 28 22 27 24 25 21 25 13 0 1 0 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #6
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #1
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #7
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #5
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #6
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #5
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #4
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #4
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #2
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #4
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #6
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v27:def v0:use #0
  MovapsRR v28:def v26:use
  PinsrwRRI v28:usedef v27:use #6
  PextrwRRI v30:def v0:use #0
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v0:use #5
  Shl32RI8 v31:usedef #8
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 29 7 25 3 25 14 11 16 27 4 25 18 8 3 29 15 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #6
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #3
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #4
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #1
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #4
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #7
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #5
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #0
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #5
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #2
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #4
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #1
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #4
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #1
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #6
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 4 15 4 21 5 10 20 29 16 14 29 5 19 14 19 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #2
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #7
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #2
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #2
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #5
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #2
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #6
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #0
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #7
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #6
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #2
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #1
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #7
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #1
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #4
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 2 11 24 22 14 31 22 0 27 22 23 26 4 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #1
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #1
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #5
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #4
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #7
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #7
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #3
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #0
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #5
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v23:def v1:use #3
  MovapsRR v24:def v22:use
  PinsrwRRI v24:usedef v23:use #5
  PextrwRRI v26:def v1:use #5
  Movzx32R8 v25:def v26:use
  PextrwRRI v27:def v0:use #2
  Shl32RI8 v27:usedef #8
  Or32RR v25:usedef v27:use
  MovapsRR v28:def v24:use
  PinsrwRRI v28:usedef v25:use #6
  PextrwRRI v30:def v0:use #4
  Shr32RI8 v30:usedef #8
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v0:use #4
  And32RI v31:usedef #65280
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 28 29 5 1 7 6 28 12 19 14 12 23 5 10 25 11 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v3:def v1:use #6
  MovapsRR v4:def v0:use
  PinsrwRRI v4:usedef v3:use #0
  PextrwRRI v6:def v0:use #2
  Shr32RI8 v6:usedef #8
  Movzx32R8 v5:def v6:use
  PextrwRRI v7:def v0:use #0
  And32RI v7:usedef #65280
  Or32RR v5:usedef v7:use
  MovapsRR v8:def v4:use
  PinsrwRRI v8:usedef v5:use #1
  PextrwRRI v10:def v0:use #3
  Shr32RI8 v10:usedef #8
  Movzx32R8 v9:def v10:use
  PextrwRRI v11:def v0:use #3
  Shl32RI8 v11:usedef #8
  Or32RR v9:usedef v11:use
  MovapsRR v12:def v8:use
  PinsrwRRI v12:usedef v9:use #2
  PextrwRRI v14:def v1:use #6
  Movzx32R8 v13:def v14:use
  PextrwRRI v15:def v0:use #6
  Shl32RI8 v15:usedef #8
  Or32RR v13:usedef v15:use
  MovapsRR v16:def v12:use
  PinsrwRRI v16:usedef v13:use #3
  PextrwRRI v18:def v1:use #1
  Shr32RI8 v18:usedef #8
  Movzx32R8 v17:def v18:use
  PextrwRRI v19:def v0:use #7
  Shl32RI8 v19:usedef #8
  Or32RR v17:usedef v19:use
  MovapsRR v20:def v16:use
  PinsrwRRI v20:usedef v17:use #4
  PextrwRRI v22:def v0:use #6
  Movzx32R8 v21:def v22:use
  PextrwRRI v23:def v1:use #3
  And32RI v23:usedef #65280
  Or32RR v21:usedef v23:use
  MovapsRR v24:def v20:use
  PinsrwRRI v24:usedef v21:use #5
  PextrwRRI v26:def v0:use #2
  Shr32RI8 v26:usedef #8
  Movzx32R8 v25:def v26:use
  PextrwRRI v27:def v0:use #5
  Shl32RI8 v27:usedef #8
  Or32RR v25:usedef v27:use
  MovapsRR v28:def v24:use
  PinsrwRRI v28:usedef v25:use #6
  PextrwRRI v30:def v1:use #4
  Shr32RI8 v30:usedef #8
  Movzx32R8 v29:def v30:use
  PextrwRRI v31:def v0:use #5
  And32RI v31:usedef #65280
  Or32RR v29:usedef v31:use
  MovapsRR v32:def v28:use
  PinsrwRRI v32:usedef v29:use #7
  return #0 #0 v32:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 30 22 13 1 21 12 21 10 7 4 4 6 6 21 20 31 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #3
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #6
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #0
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #2
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #2
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #5
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #2
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #2
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #3
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #3
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #2
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #2
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #7
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 30 9 30 13 6 16 25 27 6 28 31 20 22 26 28 18 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #4
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #7
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #0
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #4
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #5
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #6
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #7
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #2
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #3
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #5
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #6
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #1
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 4 27 8 6 8 29 27 4 23 11 20 10 25 23 16 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #2
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #5
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #4
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #3
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #4
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #5
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #2
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #3
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #5
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #2
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #5
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #4
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #3
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #0
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 15 28 1 1 9 31 13 13 6 19 0 19 7 23 12 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #7
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #6
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #0
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #0
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #4
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #7
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #6
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #1
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #0
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #1
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #3
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #3
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #6
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #5
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 17 23 7 31 26 12 23 19 19 16 8 24 20 19 26 18 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #0
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #3
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #7
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #5
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #3
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #1
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #1
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #0
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #4
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #4
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #2
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #1
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #5
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #1
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 20 0 18 9 19 23 5 19 2 15 19 16 15 13 24 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #1
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #2
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #0
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #1
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #4
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #1
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v1:use #3
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #2
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #1
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #1
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #7
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #1
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #0
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #7
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #6
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #4
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 25 7 23 10 25 28 10 24 30 4 15 9 28 27 14 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v1:use #4
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #3
  And32RI v5:usedef #65280
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v1:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #5
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v1:use #4
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #5
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #4
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v1:use #7
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #2
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #7
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #4
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v1:use #6
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #5
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #7
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #7
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 9 24 8 21 10 28 1 9 9 25 1 2 7 2 1 24 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #4
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v1:use #4
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #4
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #2
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #5
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #0
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #4
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #4
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v1:use #4
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #0
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #1
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #3
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #1
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #0
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #4
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 5 10 7 22 14 23 4 25 1 7 19 22 2 20 21 20 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #2
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #5
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #3
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v1:use #3
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #7
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v1:use #3
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #2
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v1:use #4
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #0
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #3
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v1:use #1
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v1:use #3
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #1
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v1:use #2
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v1:use #2
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v1:use #2
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #1
  Shr32RI8 v4:usedef #8
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #2
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #7
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #1
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #0
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #6
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #6
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #2
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #6
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #6
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #2
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #7
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #3
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #2
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #1
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #7
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 3 4 15 3 0 12 13 5 13 13 5 15 7 5 2 14 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #3
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #3
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #7
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #6
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #7
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #2
  And32RI v13:usedef #65280
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #1
  Shr32RI8 v16:usedef #8
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #2
  And32RI v17:usedef #65280
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #0
  Shr32RI8 v20:usedef #8
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #3
  Shl32RI8 v21:usedef #8
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #2
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #3
  Shr32RI8 v28:usedef #8
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #4
  Shl32RI8 v29:usedef #8
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #2
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #5
  Shl32RI8 v33:usedef #8
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 6 6 15 13 15 5 3 5 1 6 5 10 7 8 5 10 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #5
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #1
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #4
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #7
  And32RI v9:usedef #65280
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #5
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #3
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #1
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #6
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #3
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #7
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #2
  Shr32RI8 v24:usedef #8
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #2
  And32RI v25:usedef #65280
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #4
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #7
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #5
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #3
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 2 8 15 10 6 2 12 6 15 5 5 8 15 11 7 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  PextrwRRI v4:def v0:use #5
  Movzx32R8 v3:def v4:use
  PextrwRRI v5:def v0:use #3
  Shl32RI8 v5:usedef #8
  Or32RR v3:usedef v5:use
  MovapsRR v6:def v0:use
  PinsrwRRI v6:usedef v3:use #0
  PextrwRRI v8:def v0:use #4
  Shr32RI8 v8:usedef #8
  Movzx32R8 v7:def v8:use
  PextrwRRI v9:def v0:use #0
  Shl32RI8 v9:usedef #8
  Or32RR v7:usedef v9:use
  MovapsRR v10:def v6:use
  PinsrwRRI v10:usedef v7:use #1
  PextrwRRI v12:def v0:use #1
  Shr32RI8 v12:usedef #8
  Movzx32R8 v11:def v12:use
  PextrwRRI v13:def v0:use #1
  Shl32RI8 v13:usedef #8
  Or32RR v11:usedef v13:use
  MovapsRR v14:def v10:use
  PinsrwRRI v14:usedef v11:use #2
  PextrwRRI v16:def v0:use #1
  Movzx32R8 v15:def v16:use
  PextrwRRI v17:def v0:use #5
  Shl32RI8 v17:usedef #8
  Or32RR v15:usedef v17:use
  MovapsRR v18:def v14:use
  PinsrwRRI v18:usedef v15:use #3
  PextrwRRI v20:def v0:use #5
  Movzx32R8 v19:def v20:use
  PextrwRRI v21:def v0:use #6
  And32RI v21:usedef #65280
  Or32RR v19:usedef v21:use
  MovapsRR v22:def v18:use
  PinsrwRRI v22:usedef v19:use #4
  PextrwRRI v24:def v0:use #3
  Movzx32R8 v23:def v24:use
  PextrwRRI v25:def v0:use #5
  Shl32RI8 v25:usedef #8
  Or32RR v23:usedef v25:use
  MovapsRR v26:def v22:use
  PinsrwRRI v26:usedef v23:use #5
  PextrwRRI v28:def v0:use #6
  Movzx32R8 v27:def v28:use
  PextrwRRI v29:def v0:use #5
  And32RI v29:usedef #65280
  Or32RR v27:usedef v29:use
  MovapsRR v30:def v26:use
  PinsrwRRI v30:usedef v27:use #6
  PextrwRRI v32:def v0:use #4
  Shr32RI8 v32:usedef #8
  Movzx32R8 v31:def v32:use
  PextrwRRI v33:def v0:use #4
  And32RI v33:usedef #65280
  Or32RR v31:usedef v33:use
  MovapsRR v34:def v30:use
  PinsrwRRI v34:usedef v31:use #7
  return #0 #0 v34:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  PshufbRM v3:usedef k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 10 6 9 0 3 2 2 10 10 13 6 10 12 11 9 9 (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VpshufbRRM v3:def v0:use k1.0
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  PextrwRRI v5:def v3:use #1
  Movzx32R8 v4:def v5:use
  PextrwRRI v6:def v0:use #6
  Shl32RI8 v6:usedef #8
  Or32RR v4:usedef v6:use
  MovapsRR v7:def v0:use
  PinsrwRRI v7:usedef v4:use #0
  PextrwRRI v9:def v0:use #4
  Shr32RI8 v9:usedef #8
  Movzx32R8 v8:def v9:use
  PextrwRRI v10:def v3:use #6
  And32RI v10:usedef #65280
  Or32RR v8:usedef v10:use
  MovapsRR v11:def v7:use
  PinsrwRRI v11:usedef v8:use #1
  PextrwRRI v13:def v3:use #2
  Shr32RI8 v13:usedef #8
  Movzx32R8 v12:def v13:use
  PextrwRRI v14:def v0:use #7
  And32RI v14:usedef #65280
  Or32RR v12:usedef v14:use
  MovapsRR v15:def v11:use
  PinsrwRRI v15:usedef v12:use #2
  PextrwRRI v17:def v0:use #2
  Movzx32R8 v16:def v17:use
  PextrwRRI v18:def v0:use #7
  Shl32RI8 v18:usedef #8
  Or32RR v16:usedef v18:use
  MovapsRR v19:def v15:use
  PinsrwRRI v19:usedef v16:use #3
  PextrwRRI v21:def v0:use #4
  Shr32RI8 v21:usedef #8
  Movzx32R8 v20:def v21:use
  PextrwRRI v22:def v0:use #3
  And32RI v22:usedef #65280
  Or32RR v20:usedef v22:use
  MovapsRR v23:def v19:use
  PinsrwRRI v23:usedef v20:use #4
  PextrwRRI v25:def v3:use #0
  Shr32RI8 v25:usedef #8
  Movzx32R8 v24:def v25:use
  PextrwRRI v26:def v3:use #5
  Shl32RI8 v26:usedef #8
  Or32RR v24:usedef v26:use
  MovapsRR v27:def v23:use
  PinsrwRRI v27:usedef v24:use #5
  PextrwRRI v29:def v3:use #7
  Movzx32R8 v28:def v29:use
  PextrwRRI v30:def v3:use #1
  Shl32RI8 v30:usedef #8
  Or32RR v28:usedef v30:use
  MovapsRR v31:def v27:use
  PinsrwRRI v31:usedef v28:use #6
  PextrwRRI v33:def v0:use #1
  Shr32RI8 v33:usedef #8
  Movzx32R8 v32:def v33:use
  PextrwRRI v34:def v3:use #4
  Shl32RI8 v34:usedef #8
  Or32RR v32:usedef v34:use
  MovapsRR v35:def v31:use
  PinsrwRRI v35:usedef v32:use #7
  return #0 #0 v35:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  MovapsRR v4:def v0:use
  PshufbRM v4:usedef k1.0
  MovapsRR v5:def v3:use
  PshufbRM v5:usedef k1.1
  MovapsRR v6:def v4:use
  PorRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  MovapsRR v4:def v0:use
  PshufbRM v4:usedef k1.0
  MovapsRR v5:def v3:use
  PshufbRM v5:usedef k1.1
  MovapsRR v6:def v4:use
  PorRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  MovapsRR v4:def v0:use
  PshufbRM v4:usedef k1.0
  MovapsRR v5:def v3:use
  PshufbRM v5:usedef k1.1
  MovapsRR v6:def v4:use
  PorRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  VpshufbRRM v4:def v0:use k1.0
  VpshufbRRM v5:def v3:use k1.1
  VporRRR v6:def v4:use v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  VpshufbRRM v4:def v0:use k1.0
  VpshufbRRM v5:def v3:use k1.1
  VporRRR v6:def v4:use v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 18 12 9 29 21 15 4 14 9 7 17 26 30 18 3 24 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  load-vector-constant v4:def #1009948799793695762 #1730246602336044809
  VmovapsRR v5:def v4:use
  Vpermi2bRRM v5:usedef v0:use k1.0
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  PextrwRRI v5:def v0:use #7
  Movzx32R8 v4:def v5:use
  PextrwRRI v6:def v3:use #6
  And32RI v6:usedef #65280
  Or32RR v4:usedef v6:use
  MovapsRR v7:def v0:use
  PinsrwRRI v7:usedef v4:use #0
  PextrwRRI v9:def v3:use #2
  Shr32RI8 v9:usedef #8
  Movzx32R8 v8:def v9:use
  PextrwRRI v10:def v3:use #6
  And32RI v10:usedef #65280
  Or32RR v8:usedef v10:use
  MovapsRR v11:def v7:use
  PinsrwRRI v11:usedef v8:use #1
  PextrwRRI v13:def v3:use #0
  Movzx32R8 v12:def v13:use
  PextrwRRI v14:def v0:use #3
  Shl32RI8 v14:usedef #8
  Or32RR v12:usedef v14:use
  MovapsRR v15:def v11:use
  PinsrwRRI v15:usedef v12:use #2
  PextrwRRI v17:def v0:use #5
  Shr32RI8 v17:usedef #8
  Movzx32R8 v16:def v17:use
  PextrwRRI v18:def v3:use #2
  Shl32RI8 v18:usedef #8
  Or32RR v16:usedef v18:use
  MovapsRR v19:def v15:use
  PinsrwRRI v19:usedef v16:use #3
  PextrwRRI v21:def v3:use #1
  Shr32RI8 v21:usedef #8
  Movzx32R8 v20:def v21:use
  PextrwRRI v22:def v0:use #5
  And32RI v22:usedef #65280
  Or32RR v20:usedef v22:use
  MovapsRR v23:def v19:use
  PinsrwRRI v23:usedef v20:use #4
  PextrwRRI v25:def v0:use #0
  Shr32RI8 v25:usedef #8
  Movzx32R8 v24:def v25:use
  PextrwRRI v26:def v3:use #7
  Shl32RI8 v26:usedef #8
  Or32RR v24:usedef v26:use
  MovapsRR v27:def v23:use
  PinsrwRRI v27:usedef v24:use #5
  PextrwRRI v29:def v0:use #7
  Shr32RI8 v29:usedef #8
  Movzx32R8 v28:def v29:use
  PextrwRRI v30:def v3:use #1
  Shl32RI8 v30:usedef #8
  Or32RR v28:usedef v30:use
  MovapsRR v31:def v27:use
  PinsrwRRI v31:usedef v28:use #6
  PextrwRRI v33:def v3:use #1
  Shr32RI8 v33:usedef #8
  Movzx32R8 v32:def v33:use
  PextrwRRI v34:def v0:use #2
  And32RI v34:usedef #65280
  Or32RR v32:usedef v34:use
  MovapsRR v35:def v31:use
  PinsrwRRI v35:usedef v32:use #7
  return #0 #0 v35:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSSE3 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  MovapsRR v4:def v0:use
  PshufbRM v4:usedef k1.0
  MovapsRR v5:def v3:use
  PshufbRM v5:usedef k1.1
  MovapsRR v6:def v4:use
  PorRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.1 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  MovapsRR v4:def v0:use
  PshufbRM v4:usedef k1.0
  MovapsRR v5:def v3:use
  PshufbRM v5:usedef k1.1
  MovapsRR v6:def v4:use
  PorRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle SSE4.2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  MovapsRR v4:def v0:use
  PshufbRM v4:usedef k1.0
  MovapsRR v5:def v3:use
  PshufbRM v5:usedef k1.1
  MovapsRR v6:def v4:use
  PorRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX2 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  VpshufbRRM v4:def v0:use k1.0
  VpshufbRRM v5:def v3:use k1.1
  VporRRR v6:def v4:use v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  VpshufbRRM v4:def v0:use k1.0
  VpshufbRRM v5:def v3:use k1.1
  VporRRR v6:def v4:use v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { R"name(shuffle AVX-512 full production (module (func (param v128 v128) (result v128) (i8x16.shuffle 14 29 21 29 16 6 11 20 19 11 1 30 15 18 19 5 (local.get 0) (v128.const i32x4 1 2 3 4)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v3:def #8589934593 #17179869187
  load-vector-constant v4:def #1444254771779542286 #365655850884336403
  VmovapsRR v5:def v4:use
  Vpermi2bRRM v5:usedef v0:use k1.0
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
