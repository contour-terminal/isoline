    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  AddssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  AddssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VaddssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VaddssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VsubssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VsubssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  MulssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  MulssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VmulssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VmulssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  DivssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  DivssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VdivssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VdivssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  AddsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  AddsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VaddsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VaddsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VsubsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VsubsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  MulsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  MulsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VmulsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VmulsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  DivsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  DivsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VdivsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VdivsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE2 production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.1 production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX2 production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX-512 full production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE2 production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.1 production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX2 production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX-512 full production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatConstant SSE2 production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant SSE4.1 production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant AVX2 production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant AVX-512 full production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant SSE2 production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant SSE4.1 production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant AVX2 production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant AVX-512 full production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant SSE2 production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant SSE4.1 production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant AVX2 production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant AVX-512 full production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant SSE2 production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant SSE4.1 production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant AVX2 production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant AVX-512 full production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant SSE2 production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant SSE4.1 production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant AVX2 production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant AVX-512 full production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant SSE2 production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(floatConstant SSE4.1 production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(floatConstant AVX2 production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(floatConstant AVX-512 full production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x0
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #1
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x1
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #2
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x2
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #3
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x3
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #4
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x4
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #5
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x5
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #6
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x6
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #7
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x7
)text" },
    { R"name(rounding SSE4.1 production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX2 production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX-512 full production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE2 production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.1 production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX2 production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX-512 full production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE2 production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.1 production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX2 production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX-512 full production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE2 production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.1 production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX2 production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX-512 full production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE2 production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.1 production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX2 production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX-512 full production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE2 production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign SSE4.1 production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign AVX2 production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign AVX-512 full production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign SSE2 production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.1 production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX2 production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX-512 full production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE2 production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.1 production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX2 production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX-512 full production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE2 production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.1 production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX2 production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX-512 full production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE2 production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.1 production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX2 production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX-512 full production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE2 production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.1 production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX2 production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX-512 full production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE2 deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax SSE4.1 deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax AVX2 deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRR v3:def v0:use v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax AVX-512 full deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRR v3:def v0:use v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax SSE2 deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatMinMax SSE4.1 deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatMinMax AVX2 deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRR v3:def v0:use v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatMinMax AVX-512 full deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRR v3:def v0:use v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatConvert SSE2 production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.1 production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX2 production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX-512 full production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE2 production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.1 production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX2 production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX-512 full production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE2 production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.1 production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX2 production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX-512 full production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE2 production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.1 production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX2 production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX-512 full production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSE2 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.1 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX2 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX-512 full production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(floatVector SSE2 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #0
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #0
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x0 0x0
)text" },
    { R"name(floatVector SSE4.1 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #0
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #0
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x0 0x0
)text" },
    { R"name(floatVector SSE2 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #1
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #1
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x1 0x1
)text" },
    { R"name(floatVector SSE4.1 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #1
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #1
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x1 0x1
)text" },
    { R"name(floatVector SSE2 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #2
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #2
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x2 0x2
)text" },
    { R"name(floatVector SSE4.1 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #2
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #2
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x2 0x2
)text" },
    { R"name(floatVector SSE2 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #3
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #3
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x3 0x3
)text" },
    { R"name(floatVector SSE4.1 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #3
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #3
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x3 0x3
)text" },
    { R"name(floatVector SSE2 deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddpsRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppsRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector SSE4.1 deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddpsRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppsRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector AVX2 deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddpsRRR v3:def v0:use v1:use
  VcmppsRRRI v4:def v3:use v3:use #3
  VandpsRRM v5:def v4:use k1.0
  VandnpsRRR v6:def v4:use v3:use
  VorpsRRR v7:def v5:use v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector AVX-512 full deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddpsRRR v3:def v0:use v1:use
  VcmppsRRRI v4:def v3:use v3:use #3
  VandpsRRM v5:def v4:use k1.0
  VandnpsRRR v6:def v4:use v3:use
  VorpsRRR v7:def v5:use v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector SSE2 deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivpdRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppdRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector SSE4.1 deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivpdRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppdRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector AVX2 deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivpdRRR v3:def v0:use v1:use
  VcmppdRRRI v4:def v3:use v3:use #3
  VandpsRRM v5:def v4:use k1.0
  VandnpsRRR v6:def v4:use v3:use
  VorpsRRR v7:def v5:use v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector AVX-512 full deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivpdRRR v3:def v0:use v1:use
  VcmppdRRRI v4:def v3:use v3:use #3
  VandpsRRM v5:def v4:use k1.0
  VandnpsRRR v6:def v4:use v3:use
  VorpsRRR v7:def v5:use v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding SSE2 production windows (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v2:use
  Lea64RM v6:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #14 v6:use v4:use v5:use v3:use ? #0
  Mov64RM v7:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v8:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v7:use v7:use
  trap-if-pending #5
  MovdXR v9:def v8:use
  return #0 #0 v9:use #0 #0
constants:
register constants: 0x0
)text" },
    { R"name(rounding SSE2 production windows (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #7
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v2:use
  Lea64RM v6:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #14 v6:use v4:use v5:use v3:use ? #0
  Mov64RM v7:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v8:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v7:use v7:use
  trap-if-pending #5
  MovqXR v9:def v8:use
  return #0 #0 v9:use #0 #0
constants:
register constants: 0x7
)text" },
    { R"name(floatVector SSE2 production windows (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #0
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v4:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v7:use
  Mov64MR [p0.4+-*1+48 x0 f0 m0 c-] v10:use
  Lea64RM v16:def [p0.4+-*1+64 x0 f0 m0 c-]
  call-stub #23 v16:use v14:use v15:use v13:use ? #0
  Mov64RM v17:def [p0.4+-*1+64 x0 f0 m0 c-]
  Mov64RM v18:def [p0.4+-*1+72 x0 f0 m0 c-]
  Test64RR v17:use v17:use
  trap-if-pending #5
  Mov32RI v19:def #0
  Mov64RR v20:def p0.15:use
  Mov64RR v21:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v6:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v9:use
  Mov64MR [p0.4+-*1+48 x0 f0 m0 c-] v12:use
  Lea64RM v22:def [p0.4+-*1+64 x0 f0 m0 c-]
  call-stub #23 v22:use v20:use v21:use v19:use ? #0
  Mov64RM v23:def [p0.4+-*1+64 x0 f0 m0 c-]
  Mov64RM v24:def [p0.4+-*1+72 x0 f0 m0 c-]
  Test64RR v23:use v23:use
  trap-if-pending #5
  MovqXR v25:def v18:use
  MovqXR v26:def v24:use
  MovapsRR v27:def v25:use
  PunpcklqdqRR v27:usedef v26:use
  return #0 #0 v27:use #0 #0
constants:
register constants: 0x0 0x0
)text" },
// SSSE3, SSE4.2 and AVX alone (VEX without SSE4.1's rows or FMA), captured from the tree before the first float
// row was converted (a07362528), with the float cases of this tree.
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtssRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  SqrtsdRR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2ss64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd32 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsi2sd64 v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtsd2ss v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvtss2sd v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqXR v2:def v0:use
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivssRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivssRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  SubsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MulsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRR v3:def v0:use v1:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  AddssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  AddssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VaddssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VsubssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  MulssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  MulssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VmulssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  DivssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  MovapsRR v9:def v0:use
  DivssRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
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
  VdivssRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  AddsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  AddsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VaddsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  SubsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VsubsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  MulsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  MulsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VmulsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  DivsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  MovapsRR v9:def v0:use
  DivsdRM v9:usedef [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  Mov64RR v1:def p0.7:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v7:def v1:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  VdivsdRRM v9:def v0:use [v4+v8*1+0 x0 f0 m0 c-]
  return #0 #0 v9:use #0 #0
constants: 0x0
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc0400000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40e00000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3fc00000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulssRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulssRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x40200000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  SubsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VsubsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0xc008000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  DivsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x401c000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  AddsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x3ff8000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSSE3 production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatArithmetic SSE4.2 production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v2:def v0:use
  MulsdRM v2:usedef k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatArithmetic AVX alone production (module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #4
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  VmulsdRRM v2:def v0:use k0.0
  return #0 #0 v2:use #0 #0
constants: 0x4004000000000000
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #4 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #11 v5:def
  Movzx32R8 v6:def v5:use
  And32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #5 v3:def
  Movzx32R8 v4:def v3:use
  Setcc8R #10 v5:def
  Movzx32R8 v6:def v5:use
  Or32RR v4:usedef v6:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #7 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v1:use v0:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSSE3 production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare SSE4.2 production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatCompare AVX alone production (module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v1:use
  Setcc8R #3 v3:def
  Movzx32R8 v4:def v3:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { R"name(floatConstant SSSE3 production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant SSE4.2 production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant AVX alone production (module (func (result f32) (f32.const 0))))name",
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
    { R"name(floatConstant SSSE3 production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant SSE4.2 production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant AVX alone production (module (func (result f32) (f32.const -1.5))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0xbfc00000
register constants:
)text" },
    { R"name(floatConstant SSSE3 production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant SSE4.2 production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant AVX alone production (module (func (result f32) (f32.const -0))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x80000000
register constants:
)text" },
    { R"name(floatConstant SSSE3 production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant SSE4.2 production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant AVX alone production (module (func (result f64) (f64.const 0))))name",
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
    { R"name(floatConstant SSSE3 production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant SSE4.2 production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant AVX alone production (module (func (result f64) (f64.const 1e300))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7e37e43c8800759c
register constants:
)text" },
    { R"name(floatConstant SSSE3 production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(floatConstant SSE4.2 production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(floatConstant AVX alone production (module (func (result f64) (f64.const nan:0x1))))name",
      R"text(B0:
  entry #1 #2 #2
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovsdRM v1:def k0.0
  return #0 #0 v1:use #0 #0
constants: 0x7ff0000000000001
register constants:
)text" },
    { R"name(rounding SSSE3 production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x0
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f32) (result f32) (f32.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x0
)text" },
    { R"name(rounding SSSE3 production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #1
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x1
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f32) (result f32) (f32.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #1
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x1
)text" },
    { R"name(rounding SSSE3 production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #2
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x2
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f32) (result f32) (f32.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #2
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x2
)text" },
    { R"name(rounding SSSE3 production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #3
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x3
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundssRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f32) (result f32) (f32.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #3
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x3
)text" },
    { R"name(rounding SSSE3 production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #4
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x4
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #10
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f64) (result f64) (f64.ceil (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #4
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x4
)text" },
    { R"name(rounding SSSE3 production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #5
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x5
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #9
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f64) (result f64) (f64.floor (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #5
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x5
)text" },
    { R"name(rounding SSSE3 production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #6
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x6
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #11
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f64) (result f64) (f64.trunc (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #6
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x6
)text" },
    { R"name(rounding SSSE3 production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #7
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x7
)text" },
    { R"name(rounding SSE4.2 production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  RoundsdRRI v2:def v0:use #8
  return #0 #0 v2:use #0 #0
constants:
register constants:
)text" },
    { R"name(rounding AVX alone production (module (func (param f64) (result f64) (f64.nearest (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #7
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x7
)text" },
    { R"name(floatSign SSSE3 production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.2 production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX alone production (module (func (param f32) (result f32) (f32.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  And32RI v2:usedef #2147483647
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSSE3 production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.2 production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX alone production (module (func (param f32) (result f32) (f32.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Xor32RI v2:usedef #2147483648
  MovdXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSSE3 production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.2 production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX alone production (module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v3:def v0:use
  MovdRX v4:def v1:use
  And32RI v3:usedef #2147483647
  And32RI v4:usedef #2147483648
  Or32RR v3:usedef v4:use
  MovdXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSSE3 production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.2 production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX alone production (module (func (param f64) (result f64) (f64.abs (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Shl64RI8 v2:usedef #1
  Shr64RI8 v2:usedef #1
  MovqXR v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSSE3 production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign SSE4.2 production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign AVX alone production (module (func (param f64) (result f64) (f64.neg (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov64RI v3:def #-9223372036854775808
  Xor64RR v2:usedef v3:use
  MovqXR v4:def v2:use
  return #0 #0 v4:use #0 #0
constants:
register constants: 0x8000000000000000
)text" },
    { R"name(floatSign SSSE3 production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign SSE4.2 production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatSign AVX alone production (module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  MovqRX v4:def v1:use
  Shl64RI8 v3:usedef #1
  Shr64RI8 v3:usedef #1
  Shr64RI8 v4:usedef #63
  Shl64RI8 v4:usedef #63
  Or64RR v3:usedef v4:use
  MovqXR v5:def v3:use
  return #0 #0 v5:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSSE3 production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.2 production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX alone production (module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinssRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSSE3 production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.2 production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX alone production (module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxssRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxssRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddssRR v5:usedef v1:use
  MovdRX v6:def v3:use
  MovdRX v7:def v5:use
  UcomissRR v0:use v1:use
  Cmovcc32RR #10 v6:usedef v7:use
  MovdXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSSE3 production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.2 production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX alone production (module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MinsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MinsdRR v4:usedef v0:use
  OrpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSSE3 production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSE4.2 production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax AVX alone production (module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  MaxsdRR v3:usedef v1:use
  MovapsRR v4:def v1:use
  MaxsdRR v4:usedef v0:use
  AndpsRR v3:usedef v4:use
  MovapsRR v5:def v0:use
  AddsdRR v5:usedef v1:use
  MovqRX v6:def v3:use
  MovqRX v7:def v5:use
  UcomisdRR v0:use v1:use
  Cmovcc64RR #10 v6:usedef v7:use
  MovqXR v8:def v6:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatMinMax SSSE3 deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax SSE4.2 deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddssRR v3:usedef v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax AVX alone deterministic (module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddssRRR v3:def v0:use v1:use
  MovdRX v4:def v3:use
  Mov32RI v5:def #2143289344
  UcomissRR v3:use v3:use
  Cmovcc32RR #10 v4:usedef v5:use
  MovdXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7fc00000
)text" },
    { R"name(floatMinMax SSSE3 deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatMinMax SSE4.2 deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivsdRR v3:usedef v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatMinMax AVX alone deterministic (module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivsdRRR v3:def v0:use v1:use
  MovqRX v4:def v3:use
  Mov64RI v5:def #9221120237041090560
  UcomisdRR v3:use v3:use
  Cmovcc64RR #10 v4:usedef v5:use
  MovqXR v6:def v4:use
  return #0 #0 v6:use #0 #0
constants:
register constants: 0x7ff8000000000000
)text" },
    { R"name(floatConvert SSSE3 production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.2 production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX alone production (module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2ss64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSSE3 production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.2 production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX alone production (module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  return #0 #0 v3:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSSE3 production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.2 production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX alone production (module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2ss64 v4:def v2:use
  AddssRR v4:usedef v4:use
  Cvtsi2ss64 v5:def v0:use
  MovdRX v6:def v4:use
  MovdRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc32RR #8 v7:usedef v6:use
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSSE3 production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert SSE4.2 production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatConvert AVX alone production (module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v2:def v0:use
  Shr64RI8 v2:usedef #1
  Mov64RR v3:def v0:use
  And64RI8 v3:usedef #1
  Or64RR v2:usedef v3:use
  Cvtsi2sd64 v4:def v2:use
  AddsdRR v4:usedef v4:use
  Cvtsi2sd64 v5:def v0:use
  MovqRX v6:def v4:use
  MovqRX v7:def v5:use
  Test64RR v0:use v0:use
  Cmovcc64RR #8 v7:usedef v6:use
  MovqXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants:
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1325400064
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3472883713
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xcf000001 0x4f000000
register constants: 0x4f000000 0xcf000001
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1333788672
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbf800000 0x4f800000
register constants: 0x4f800000 0xbf800000
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4746794007248502784
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4476578029604175872
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si32 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc1e0000000200000 0x41e0000000000000
register constants: 0x41e0000000000000 0xc1e0000000200000
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4751297606875873280
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x41f0000000000000
register constants: 0x41f0000000000000 0xbff0000000000000
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1593835520
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3741319169
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Cvttss2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xdf000001 0x5f000000
register constants: 0x5f000000 0xdf000001
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomissRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovssRM v6:def k0.0
  MovssRM v7:def k0.1
  UcomissRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomissRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomissRR v0:use v0:use
  trap-if #10 #3
  Mov32RI v13:def #1602224128
  MovdXR v14:def v13:use
  UcomissRR v0:use v14:use
  trap-if #3 #2
  Mov32RI v15:def #3212836864
  MovdXR v16:def v15:use
  UcomissRR v0:use v16:use
  trap-if #6 #2
  Mov32RI v17:def #1593835520
  MovdXR v18:def v17:use
  Cvttss2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubssRR v20:usedef v18:use
  Cvttss2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomissRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbf800000 0x5f800000
register constants: 0x5f800000 0xbf800000 0x5f000000 0x8000000000000000
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4890909195324358656
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4332462841530417151
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Cvttsd2si64 v17:def v0:use
  return v17:use #0 #0 #0 #0
constants: 0xc3e0000000000001 0x43e0000000000000
register constants: 0x43e0000000000000 0xc3e0000000000001
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  UcomisdRR v0:use v0:use
  Setcc8R #5 v2:def
  Movzx32R8 v3:def v2:use
  Setcc8R #10 v4:def
  Movzx32R8 v5:def v4:use
  Or32RR v3:usedef v5:use
  Test32RR v3:use v3:use
  trap-if #5 #3
  MovsdRM v6:def k0.0
  MovsdRM v7:def k0.1
  UcomisdRR v0:use v6:use
  Setcc8R #7 v8:def
  Movzx32R8 v9:def v8:use
  UcomisdRR v7:use v0:use
  Setcc8R #7 v10:def
  Movzx32R8 v11:def v10:use
  Mov64RR v12:def v9:use
  And32RR v12:usedef v11:use
  Test32RR v12:use v12:use
  trap-if #4 #2
  UcomisdRR v0:use v0:use
  trap-if #10 #3
  Mov64RI v13:def #4895412794951729152
  MovqXR v14:def v13:use
  UcomisdRR v0:use v14:use
  trap-if #3 #2
  Mov64RI v15:def #-4616189618054758400
  MovqXR v16:def v15:use
  UcomisdRR v0:use v16:use
  trap-if #6 #2
  Mov64RI v17:def #4890909195324358656
  MovqXR v18:def v17:use
  Cvttsd2si64 v19:def v0:use
  MovapsRR v20:def v0:use
  SubsdRR v20:usedef v18:use
  Cvttsd2si64 v21:def v20:use
  Mov64RI v22:def #-9223372036854775808
  Xor64RR v21:usedef v22:use
  UcomisdRR v0:use v18:use
  Cmovcc64RR #3 v19:usedef v21:use
  return v19:use #0 #0 #0 #0
constants: 0xbff0000000000000 0x43f0000000000000
register constants: 0x43f0000000000000 0xbff0000000000000 0x43e0000000000000 0x8000000000000000
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si32 v2:def v0:use
  Mov32RI v3:def #1325400064
  MovdXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1333788672
  MovdXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovdXR v8:def v7:use
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x4f800000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si32 v2:def v0:use
  Mov64RI v3:def #4746794007248502784
  MovqXR v4:def v3:use
  Mov32RI v5:def #2147483647
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc32RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc32RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41e0000000000000 0x7fffffff 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4751297606875873280
  MovqXR v4:def v3:use
  Mov32RI v5:def #4294967295
  Mov32RI v6:def #0
  Mov32RI v7:def #0
  MovqXR v8:def v7:use
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v8:use
  Cmovcc64RR #2 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x41f0000000000000 0xffffffff 0x0 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttss2si64 v2:def v0:use
  Mov32RI v3:def #1593835520
  MovdXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomissRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomissRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #1593835520
  MovdXR v3:def v2:use
  Cvttss2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubssRR v5:usedef v3:use
  Cvttss2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomissRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov32RI v8:def #1602224128
  MovdXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovdXR v13:def v12:use
  UcomissRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomissRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x5f000000 0x8000000000000000 0x5f800000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cvttsd2si64 v2:def v0:use
  Mov64RI v3:def #4890909195324358656
  MovqXR v4:def v3:use
  Mov64RI v5:def #9223372036854775807
  Mov32RI v6:def #0
  UcomisdRR v0:use v4:use
  Cmovcc64RR #3 v2:usedef v5:use
  UcomisdRR v0:use v0:use
  Cmovcc64RR #10 v2:usedef v6:use
  return v2:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x7fffffffffffffff 0x0
)text" },
    { R"name(truncation SSSE3 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation SSE4.2 production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(truncation AVX alone production (module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))name",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI v2:def #4890909195324358656
  MovqXR v3:def v2:use
  Cvttsd2si64 v4:def v0:use
  MovapsRR v5:def v0:use
  SubsdRR v5:usedef v3:use
  Cvttsd2si64 v6:def v5:use
  Mov64RI v7:def #-9223372036854775808
  Xor64RR v6:usedef v7:use
  UcomisdRR v0:use v3:use
  Cmovcc64RR #3 v4:usedef v6:use
  Mov64RI v8:def #4895412794951729152
  MovqXR v9:def v8:use
  Mov64RI32 v10:def #-1
  Mov32RI v11:def #0
  Mov32RI v12:def #0
  MovqXR v13:def v12:use
  UcomisdRR v0:use v9:use
  Cmovcc64RR #3 v4:usedef v10:use
  UcomisdRR v0:use v13:use
  Cmovcc64RR #2 v4:usedef v11:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x43e0000000000000 0x8000000000000000 0x43f0000000000000 0xffffffffffffffff 0x0 0x0
)text" },
    { R"name(floatVector SSSE3 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #0
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #0
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x0 0x0
)text" },
    { R"name(floatVector SSE4.2 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #0
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #0
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x0 0x0
)text" },
    { R"name(floatVector AVX alone production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #0
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #0
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  VpunpcklqdqRRR v25:def v23:use v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x0 0x0
)text" },
    { R"name(floatVector SSSE3 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #1
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #1
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x1 0x1
)text" },
    { R"name(floatVector SSE4.2 production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #1
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #1
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x1 0x1
)text" },
    { R"name(floatVector AVX alone production (module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #1
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #1
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  VpunpcklqdqRRR v25:def v23:use v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x1 0x1
)text" },
    { R"name(floatVector SSSE3 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #2
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #2
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x2 0x2
)text" },
    { R"name(floatVector SSE4.2 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #2
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #2
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x2 0x2
)text" },
    { R"name(floatVector AVX alone production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #2
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #2
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  VpunpcklqdqRRR v25:def v23:use v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x2 0x2
)text" },
    { R"name(floatVector SSSE3 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #3
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #3
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x3 0x3
)text" },
    { R"name(floatVector SSE4.2 production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #3
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #3
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  MovapsRR v25:def v23:use
  PunpcklqdqRR v25:usedef v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x3 0x3
)text" },
    { R"name(floatVector AVX alone production (module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))name",
      R"text(B0:
  entry #1 #2 #7
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v4:def v0:use
  PshufdRRI v5:def v0:use #238
  MovqRX v6:def v5:use
  MovqRX v7:def v1:use
  PshufdRRI v8:def v1:use #238
  MovqRX v9:def v8:use
  MovqRX v10:def v2:use
  PshufdRRI v11:def v2:use #238
  MovqRX v12:def v11:use
  Mov32RI v13:def #3
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  call-stub #23 v14:use v15:use v13:use v4:use v7:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov32RI v18:def #3
  Mov64RR v19:def p0.15:use
  Mov64RR v20:def p0.14:use
  call-stub #23 v19:use v20:use v18:use v6:use v9:use v12:use ? v21:def v22:def
  Test64RR v21:use v21:use
  trap-if-pending #5
  MovqXR v23:def v17:use
  MovqXR v24:def v22:use
  VpunpcklqdqRRR v25:def v23:use v24:use
  return #0 #0 v25:use #0 #0
constants:
register constants: 0x3 0x3
)text" },
    { R"name(floatVector SSSE3 deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddpsRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppsRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector SSE4.2 deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  AddpsRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppsRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector AVX alone deterministic (module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VaddpsRRR v3:def v0:use v1:use
  VcmppsRRRI v4:def v3:use v3:use #3
  VandpsRRM v5:def v4:use k1.0
  VandnpsRRR v6:def v4:use v3:use
  VorpsRRR v7:def v5:use v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector SSSE3 deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivpdRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppdRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector SSE4.2 deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovapsRR v3:def v0:use
  DivpdRR v3:usedef v1:use
  MovapsRR v4:def v3:use
  CmppdRRI v4:usedef v3:use #3
  MovapsRR v5:def v4:use
  AndpsRM v5:usedef k1.0
  MovapsRR v6:def v4:use
  AndnpsRR v6:usedef v3:use
  MovapsRR v7:def v5:use
  OrpsRR v7:usedef v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { R"name(floatVector AVX alone deterministic (module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))name",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  VdivpdRRR v3:def v0:use v1:use
  VcmppdRRRI v4:def v3:use v3:use #3
  VandpsRRM v5:def v4:use k1.0
  VandnpsRRR v6:def v4:use v3:use
  VorpsRRR v7:def v5:use v6:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
