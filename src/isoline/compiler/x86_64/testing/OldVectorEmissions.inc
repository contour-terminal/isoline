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
