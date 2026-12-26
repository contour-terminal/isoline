    { "zero-extended index twice",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov64RR v7:def v6:use
  Add32RM v7:usedef [v3+v5*1+4 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "zero-extended index known",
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
  Lea32RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Mov32RM v7:def [v4+v6*1+0 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "zero-extended index checked",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-4 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  Lea64RM v9:def [v6+-*1+4 x0 f0 m0 c-]
  Cmp64RR v9:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov64RR v10:def v8:use
  Add32RM v10:usedef [v3+v9*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "zero-extended index checked off",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-4 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  Lea64RM v9:def [v6+-*1+4 x0 f0 m0 c-]
  Cmp64RR v9:use v5:use
  trap-if #7 #4
  Mov64RR v10:def v8:use
  Add32RM v10:usedef [v3+v9*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "zero-extended quotient",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #7
  Test32RR v2:use v2:use
  trap-if #4 #1
  Mov32RR v3:def v0:use
  Imul64RRI v4:def v3:use #613566757
  Shr64RI8 v4:usedef #32
  Add64RR v4:usedef v3:use
  Shr64RI8 v4:usedef #3
  Mov32RI v5:def #9
  Test32RR v5:use v5:use
  trap-if #4 #1
  Imul64RRI v6:def v3:use #954437177
  Shr64RI8 v6:usedef #33
  Lea32RM v7:def [v4+v6*1+0 x0 f0 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants: 0x7 0x9
)text" },
    { "zero-extended remainder",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #7
  Test32RR v2:use v2:use
  trap-if #4 #1
  Mov32RR v3:def v0:use
  Imul64RRI v4:def v3:use #613566757
  Shr64RI8 v4:usedef #32
  Add64RR v4:usedef v3:use
  Shr64RI8 v4:usedef #3
  Imul32RRI v5:def v4:use #7
  Sub32RR v3:usedef v5:use
  Mov32RI v6:def #9
  Test32RR v6:use v6:use
  trap-if #4 #1
  Mov32RR v7:def v0:use
  Imul64RRI v8:def v7:use #954437177
  Shr64RI8 v8:usedef #33
  Imul32RRI v9:def v8:use #9
  Sub32RR v7:usedef v9:use
  Lea32RM v10:def [v3+v7*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants:
register constants: 0x7 0x9
)text" },
    { "zero-extended remainder known",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+v1*1+0 x0 f0 m0 c-]
  Mov32RI v4:def #7
  Test32RR v4:use v4:use
  trap-if #4 #1
  Imul64RRI v5:def v3:use #613566757
  Shr64RI8 v5:usedef #32
  Add64RR v5:usedef v3:use
  Shr64RI8 v5:usedef #3
  Imul32RRI v6:def v5:use #7
  Mov64RR v7:def v3:use
  Sub32RR v7:usedef v6:use
  return v7:use #0 #0 #0 #0
constants:
register constants: 0x7
)text" },
    { "zero-extended conversions",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v2:def v0:use
  Cvtsi2sd64 v3:def v2:use
  Cvtsi2ss64 v4:def v2:use
  Cvtss2sd v5:def v4:use
  MovapsRR v6:def v3:use
  AddsdRR v6:usedef v5:use
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { "zero-extended table index",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v3:def v0:use
  Mov64RM v4:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RR v5:def v3:use
  Shl64RI8 v5:usedef #4
  Lea64RM v6:def [v4+v5*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v2+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v6:usedef k0.0
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Test8RR v7:use v7:use
  Setcc8R #4 v8:def
  Movzx32R8 v9:def v8:use
  Mov64RM v10:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+0 x0 f0 m0 c-]
  Mov64RR v12:def v3:use
  Shl64RI8 v12:usedef #4
  Lea64RM v13:def [v11+v12*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v10+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v13:usedef k0.0
  Mov64RM v14:def [v13+-*1+0 x0 f0 m0 c-]
  Test8RR v14:use v14:use
  Setcc8R #4 v15:def
  Movzx32R8 v16:def v15:use
  Lea32RM v17:def [v9+v16*1+0 x0 f0 m0 c-]
  return v17:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "zero-extended table index off",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v3:def v0:use
  Mov64RM v4:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RR v5:def v3:use
  Shl64RI8 v5:usedef #4
  Lea64RM v6:def [v4+v5*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v2+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Test8RR v7:use v7:use
  Setcc8R #4 v8:def
  Movzx32R8 v9:def v8:use
  Mov64RM v10:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+0 x0 f0 m0 c-]
  Mov64RR v12:def v3:use
  Shl64RI8 v12:usedef #4
  Lea64RM v13:def [v11+v12*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v10+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v14:def [v13+-*1+0 x0 f0 m0 c-]
  Test8RR v14:use v14:use
  Setcc8R #4 v15:def
  Movzx32R8 v16:def v15:use
  Lea32RM v17:def [v9+v16*1+0 x0 f0 m0 c-]
  return v17:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "bound less thrice",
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
  Lea64RM v6:def [v5+-*1+-1 x0 f0 m0 c-]
  Lea64RM v7:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v8:def v0:use
  Mov64RR v9:def v8:use
  Cmp64RR v9:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov32RM v10:def [v4+v9*1+0 x0 f0 m0 c-]
  Mov32RR v11:def v1:use
  Mov64RR v12:def v11:use
  Cmp64RR v12:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v12:usedef k0.0
  Mov64RR v13:def v10:use
  Add32RM v13:usedef [v4+v12*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v8:use
  Cmp64RR v14:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v14:usedef k0.0
  Movzx32M8 v15:def [v4+v14*1+0 x0 f0 m0 c-]
  Lea32RM v16:def [v13+v15*1+0 x0 f0 m0 c-]
  return v16:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "bound less thrice off",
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
  Lea64RM v6:def [v5+-*1+-1 x0 f0 m0 c-]
  Lea64RM v7:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v8:def v0:use
  Mov64RR v9:def v8:use
  Cmp64RR v9:use v7:use
  trap-if #7 #4
  Mov32RM v10:def [v4+v9*1+0 x0 f0 m0 c-]
  Mov32RR v11:def v1:use
  Mov64RR v12:def v11:use
  Cmp64RR v12:use v7:use
  trap-if #7 #4
  Mov64RR v13:def v10:use
  Add32RM v13:usedef [v4+v12*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v8:use
  Cmp64RR v14:use v6:use
  trap-if #7 #4
  Movzx32M8 v15:def [v4+v14*1+0 x0 f0 m0 c-]
  Lea32RM v16:def [v13+v15*1+0 x0 f0 m0 c-]
  return v16:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "bound less of sizes",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Lea64RM v7:def [v5+-*1+-8 x0 f0 m0 c-]
  Mov32RR v8:def v0:use
  Mov64RR v9:def v8:use
  Cmp64RR v9:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov64RM v10:def [v4+v9*1+0 x0 f0 m0 c-]
  Mov32RR v11:def v1:use
  Mov64RR v12:def v11:use
  Cmp64RR v12:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v12:usedef k0.0
  Mov32RM v13:def [v4+v12*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v13:use
  Mov64RR v15:def v11:use
  Cmp64RR v15:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Mov64RR v16:def v14:use
  Add64RM v16:usedef [v4+v15*1+0 x0 f0 m0 c-]
  Lea64RM v17:def [v10+v16*1+0 x0 f0 m0 c-]
  return v17:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "bound less across blocks",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-4 x0 f0 m0 c-]
  branch v0:use L2 L3
B2:
  Mov32RR v9:def v0:use
  Mov64RR v10:def v9:use
  Cmp64RR v10:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v10:usedef k0.0
  Mov32RM v11:def [v3+v10*1+0 x0 f0 m0 c-]
  return v11:use #0 #0 #0 #0
B3:
  Jmp L4
B4:
  Mov32RR v6:def v0:use
  Lea64RM v7:def [v6+-*1+8 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "checked array twice",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v4:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov32RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v4+-*1+16 x0 f0 m0 c-]
  Mov64RR v8:def v0:use
  Shr64RI8 v8:usedef #32
  Mov32RR v9:def v8:use
  Sub32RR v9:usedef v6:use
  Lea64RM v10:def [v9+-*1+16 x0 f0 m0 c-]
  Cmp64RR v10:use v7:use
  trap-if #7 #28
  Mov32RM v11:def [v5+v8*1+8 x0 f0 m0 c-]
  Mov32RR v12:def v1:use
  Cmp32RR v12:use v11:use
  trap-if #3 #23
  Cmovcc64RM #3 v12:usedef k0.0
  Lea64RM v13:def [v9+v12*4+20 x0 f0 m0 c-]
  Cmp64RR v13:use v7:use
  trap-if #7 #28
  Lea64RM v14:def [v5+v12*4+0 x0 f0 m0 c-]
  Mov32RM v15:def [v14+v8*1+16 x0 f0 m0 c-]
  Mov32RR v16:def v2:use
  Cmp32RR v16:use v11:use
  trap-if #3 #23
  Cmovcc64RM #3 v16:usedef k0.0
  Lea64RM v17:def [v9+v16*4+20 x0 f0 m0 c-]
  Cmp64RR v17:use v7:use
  trap-if #7 #28
  Lea64RM v18:def [v5+v16*4+0 x0 f0 m0 c-]
  Mov32RM v19:def [v18+v8*1+16 x0 f0 m0 c-]
  Lea32RM v20:def [v15+v19*1+0 x0 f0 m0 c-]
  return v20:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "checked array length after",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov32RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [v3+-*1+16 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Shr64RI8 v7:usedef #32
  Mov32RR v8:def v7:use
  Sub32RR v8:usedef v5:use
  Lea64RM v9:def [v8+-*1+16 x0 f0 m0 c-]
  Cmp64RR v9:use v6:use
  trap-if #7 #28
  Mov32RM v10:def [v4+v7*1+8 x0 f0 m0 c-]
  Mov32RR v11:def v1:use
  Cmp32RR v11:use v10:use
  trap-if #3 #23
  Cmovcc64RM #3 v11:usedef k0.0
  Lea64RM v12:def [v8+v11*4+20 x0 f0 m0 c-]
  Cmp64RR v12:use v6:use
  trap-if #7 #28
  Lea64RM v13:def [v4+v11*4+0 x0 f0 m0 c-]
  Mov32RM v14:def [v13+v7*1+16 x0 f0 m0 c-]
  Lea32RM v15:def [v14+v10*1+0 x0 f0 m0 c-]
  return v15:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "checked array length",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v2:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov32RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [v2+-*1+16 x0 f0 m0 c-]
  Mov64RR v6:def v0:use
  Shr64RI8 v6:usedef #32
  Mov32RR v7:def v6:use
  Sub32RR v7:usedef v4:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v5:use
  trap-if #7 #28
  Mov32RM v9:def [v3+v6*1+8 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "checked arrays",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v4:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov32RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v4+-*1+16 x0 f0 m0 c-]
  Mov64RR v8:def v0:use
  Shr64RI8 v8:usedef #32
  Mov32RR v9:def v8:use
  Sub32RR v9:usedef v6:use
  Lea64RM v10:def [v9+-*1+16 x0 f0 m0 c-]
  Cmp64RR v10:use v7:use
  trap-if #7 #28
  Mov32RM v11:def [v5+v8*1+8 x0 f0 m0 c-]
  Mov32RR v12:def v2:use
  Cmp32RR v12:use v11:use
  trap-if #3 #23
  Lea64RM v13:def [v9+v12*1+17 x0 f0 m0 c-]
  Cmp64RR v13:use v7:use
  trap-if #7 #28
  Lea64RM v14:def [v5+v12*1+0 x0 f0 m0 c-]
  Movzx32M8 v15:def [v14+v8*1+16 x0 f0 m0 c-]
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RR v16:def v1:use
  Shr64RI8 v16:usedef #32
  Mov32RR v17:def v16:use
  Sub32RR v17:usedef v6:use
  Lea64RM v18:def [v17+-*1+16 x0 f0 m0 c-]
  Cmp64RR v18:use v7:use
  trap-if #7 #28
  Mov32RM v19:def [v5+v16*1+8 x0 f0 m0 c-]
  Mov32RR v20:def v2:use
  Cmp32RR v20:use v19:use
  trap-if #3 #23
  Lea64RM v21:def [v17+v20*1+17 x0 f0 m0 c-]
  Cmp64RR v21:use v7:use
  trap-if #7 #28
  Lea64RM v22:def [v5+v20*1+0 x0 f0 m0 c-]
  Movsx32M8 v23:def [v22+v16*1+16 x0 f0 m0 c-]
  Lea32RM v24:def [v15+v23*1+0 x0 f0 m0 c-]
  return v24:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded less",
      R"text(B0:
  entry #1 #2 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v5:def v2:use
  Mov64RR v6:def v1:use
  Cmp32RR v0:use v3:use
  Cmovcc64RR #12 v5:usedef v6:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded byte immediate",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v2:use
  Mov64RR v5:def v1:use
  Cmp32RI8 v0:use #5
  Cmovcc64RR #2 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded word immediate",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v2:use
  Mov64RR v5:def v1:use
  Cmp64RI v0:use #1000
  Cmovcc64RR #13 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded zero test",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v2:use
  Mov64RR v5:def v1:use
  Test64RR v0:use v0:use
  Cmovcc64RR #4 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded float",
      R"text(B0:
  entry #1 #2 #9
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Mov64RR v2:def p0.7:use
  Mov64RR v3:def p0.6:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v5:def v3:use
  Mov64RR v6:def v2:use
  UcomisdRR v1:use v0:use
  Cmovcc64RR #7 v5:usedef v6:use
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded float swapped",
      R"text(B0:
  entry #1 #2 #9
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  MovapsRR v2:def p1.2:use
  MovapsRR v3:def p1.3:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v5:def v3:use
  MovqRX v6:def v2:use
  UcomissRR v0:use v1:use
  Cmovcc64RR #7 v5:usedef v6:use
  MovqXR v7:def v5:use
  return #0 #0 v7:use #0 #0
constants:
register constants:
)text" },
    { "folded null test",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  MovapsRR v1:def p1.0:use
  MovapsRR v2:def p1.1:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  Setcc8R #4 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  MovapsRR v8:def v7:use
  PandRR v8:usedef v1:use
  MovapsRR v9:def v7:use
  PandnRR v9:usedef v2:use
  MovapsRR v10:def v8:use
  PorRR v10:usedef v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "folded and",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v2:use
  Mov64RR v5:def v1:use
  Test32RI v0:use #8
  Cmovcc64RR #5 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded and's zero test",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v4:def v2:use
  Mov64RR v5:def v1:use
  Test64RI v0:use #255
  Cmovcc64RR #4 v4:usedef v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "folded vex",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  MovapsRR v1:def p1.0:use
  MovapsRR v2:def p1.1:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  Setcc8R #4 v4:def
  Movzx32R8 v5:def v4:use
  Neg32R v5:usedef
  MovdXR v6:def v5:use
  PshufdRRI v7:def v6:use #0
  VpandRRR v8:def v7:use v1:use
  VpandnRRR v9:def v7:use v2:use
  VporRRR v10:def v8:use v9:use
  return #0 #0 v10:use #0 #0
constants:
register constants:
)text" },
    { "table view of table 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v3:def v0:use
  Mov64RM v4:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RR v5:def v3:use
  Shl64RI8 v5:usedef #4
  Lea64RM v6:def [v4+v5*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v2+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v6:usedef k0.0
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Test8RR v7:use v7:use
  Setcc8R #4 v8:def
  Movzx32R8 v9:def v8:use
  Mov64RM v10:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+0 x0 f0 m0 c-]
  Mov64RR v12:def v3:use
  Shl64RI8 v12:usedef #4
  Lea64RM v13:def [v11+v12*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v10+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v13:usedef k0.0
  Mov64RM v14:def [v13+-*1+0 x0 f0 m0 c-]
  Test8RR v14:use v14:use
  Setcc8R #4 v15:def
  Movzx32R8 v16:def v15:use
  Lea32RM v17:def [v9+v16*1+0 x0 f0 m0 c-]
  return v17:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "table view of table 1",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v4:def v0:use
  Mov64RM v5:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RR v6:def v4:use
  Shl64RI8 v6:usedef #4
  Lea64RM v7:def [v5+v6*1+0 x0 f0 m0 c-]
  Cmp64RM v4:use [v3+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v7:usedef k0.0
  Mov64RM v8:def [v7+-*1+0 x0 f0 m0 c-]
  Test8RR v8:use v8:use
  Setcc8R #4 v9:def
  Movzx32R8 v10:def v9:use
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "table sizes",
      R"text(B0:
  entry #1 #2 #3
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v1:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v2:def [v1+-*1+8 x0 f0 m0 c-]
  Mov32RR v3:def v2:use
  Mov64RM v4:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Mov32RR v7:def v6:use
  Lea32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  return v8:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "dispatch rows of a call_ref",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v3:usedef #32
  Or64RI v3:usedef #1
  Mov64RM v4:def [p0.15+-*1+56 x0 f0 m0 c-]
  Test8RR v3:use v3:use
  trap-if #4 #9
  Mov64RR v5:def v3:use
  Shr64RI8 v5:usedef #32
  Lea64RM v6:def [-+v5*4+0 x0 f0 m0 c-]
  Lea64RM v7:def [v4+v6*8+0 x0 f0 m0 c-]
  Cmp32RM v5:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v7:usedef k0.0
  Mov64RR v8:def p0.14:use
  call-dispatched v7:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v9:def #0 #0 #0 #1 #0 #0
  restore-instance-context v8:use
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "dispatch rows of a call_ref off",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v3:usedef #32
  Or64RI v3:usedef #1
  Mov64RM v4:def [p0.15+-*1+56 x0 f0 m0 c-]
  Test8RR v3:use v3:use
  trap-if #4 #9
  Mov64RR v5:def v3:use
  Shr64RI8 v5:usedef #32
  Lea64RM v6:def [-+v5*4+0 x0 f0 m0 c-]
  Lea64RM v7:def [v4+v6*8+0 x0 f0 m0 c-]
  Mov64RR v8:def p0.14:use
  call-dispatched v7:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v9:def #0 #0 #0 #1 #0 #0
  restore-instance-context v8:use
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "dispatch rows of table.set",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v3:usedef #32
  Or64RI v3:usedef #1
  Mov64RM v4:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Mov64RM v6:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RR v7:def v5:use
  Shl64RI8 v7:usedef #4
  Lea64RM v8:def [v6+v7*1+0 x0 f0 m0 c-]
  Cmp64RM v5:use [v4+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v8:usedef k0.0
  Mov64RM v9:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v8+-*1+0 x0 f0 m0 c-] v3:use
  Mov64RR v10:def v3:use
  Shr64RI8 v10:usedef #32
  Lea64RM v11:def [-+v10*4+0 x0 f0 m0 c-]
  Lea64RM v12:def [v9+v11*8+0 x0 f0 m0 c-]
  Cmp32RM v10:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v12:usedef k0.0
  Movzx32R8 v13:def v3:use
  Cmp32RI8 v13:use #1
  Cmovcc64RM #5 v12:usedef k0.0
  Mov64MR [v8+-*1+8 x0 f0 m0 c-] v12:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "dispatch rows of a function cast",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov32RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [v2+-*1+16 x0 f0 m0 c-]
  Mov64RM v6:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [p0.15+-*1+56 x0 f0 m0 c-]
  Movzx32R8 v9:def v0:use
  Lea64RM v10:def [v2+-*1+48 x0 f0 m0 c-]
  Mov64RR v12:def v0:use
  Shr64RI8 v12:usedef #32
  Lea64RM v13:def [-+v12*4+0 x0 f0 m0 c-]
  Lea64RM v14:def [v8+v13*8+0 x0 f0 m0 c-]
  Cmp32RM v12:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v14:usedef k0.0
  Movzx32R8 v15:def v0:use
  Cmp32RI8 v15:use #1
  Cmovcc64RM #5 v14:usedef k0.0
  Lea64RM v11:def [v14+-*1+16 x0 f0 m0 c-]
  Test64RR v14:use v14:use
  Cmovcc64RR #4 v11:usedef v10:use
  Cmp32RI8 v9:use #1
  Setcc8R #4 v16:def
  Movzx32R8 v17:def v16:use
  Mov32RM v18:def [v11+-*1+0 x0 f0 m0 c-]
  Mov64RM v19:def [v2+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v18:usedef #4
  Lea64RM v20:def [v19+v18*1+0 x0 f0 m0 c-]
  Mov32RM v21:def [v20+-*1+8 x0 f0 m0 c-]
  Mov64RM v22:def [v20+-*1+0 x0 f0 m0 c-]
  Mov32RI v23:def #0
  Cmp32RI v21:use #0
  Setcc8R #3 v24:def
  Movzx32R8 v25:def v24:use
  Cmovcc64RM #2 v23:usedef k0.0
  Mov32RM v26:def [v22+v23*4+0 x0 f0 m0 c-]
  Cmp32RR v26:use v7:use
  Setcc8R #4 v27:def
  Movzx32R8 v28:def v27:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v17:use
  return v25:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
