    { "clamp64 on 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Cmp64RR v7:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v4+v7*1+0 x0 f0 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp64 on 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #16
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v9:def [v4+v7*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "clamp64 on 7fffffff",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #2147483647
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v9:def [v4+v7*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "clamp64 on 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Mov32RI v8:def #2147483648
  Add64RR v7:usedef v8:use
  Mov64RI32 v9:def #-1
  Cmovcc64RR #2 v7:usedef v9:use
  Cmp64RR v7:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v10:def [v4+v7*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants: 0x80000000 0xffffffffffffffff
)text" },
    { "clamp64 off 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #16
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v6:use
  trap-if #7 #4
  Mov32RM v9:def [v4+v7*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants: 0xffffffffffffffff
)text" },
    { "clamp64 off 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Mov32RI v8:def #2147483648
  Add64RR v7:usedef v8:use
  Mov64RI32 v9:def #-1
  Cmovcc64RR #2 v7:usedef v9:use
  Cmp64RR v7:use v6:use
  trap-if #7 #4
  Mov32RM v10:def [v4+v7*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants:
register constants: 0x80000000 0xffffffffffffffff
)text" },
    { "clamp64 on sum 16",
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
  Lea64RM v7:def [v0+v1*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v7:use
  Add64RI v8:usedef #16
  Mov64RI32 v9:def #-1
  Cmovcc64RR #2 v8:usedef v9:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v10:def [v4+v8*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "pointer64 on 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v4+v0*1+0 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #4
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v6:usedef k0.0
  Mov32RM v9:def [v6+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "pointer64 on 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v4+v0*1+16 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #20
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v6:usedef k0.0
  Mov32RM v9:def [v6+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "pointer64 on 7ffffff0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v4+v0*1+2147483632 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #2147483636
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v6:usedef k0.0
  Mov32RM v9:def [v6+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "pointer64 on 7fffffff",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v4+v0*1+2147483647 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Mov32RI v8:def #2147483651
  Add64RR v7:usedef v8:use
  Mov64RI32 v9:def #-1
  Cmovcc64RR #2 v7:usedef v9:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v6:usedef k0.0
  Mov32RM v10:def [v6+-*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants: 0x80000003 0xffffffffffffffff
)text" },
    { "pointer64 on 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov64RR v6:def v4:use
  Add64RR v6:usedef v0:use
  Mov32RI v7:def #2147483648
  Add64RR v6:usedef v7:use
  Mov64RR v8:def v0:use
  Mov32RI v9:def #2147483652
  Add64RR v8:usedef v9:use
  Mov64RI32 v10:def #-1
  Cmovcc64RR #2 v8:usedef v10:use
  Cmp64RR v8:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v6:usedef k0.0
  Mov32RM v11:def [v6+-*1+0 x0 f0 m0 c-]
  return v11:use #0 #0 #0 #0
constants: 0x0
register constants: 0x80000000 0x80000004 0xffffffffffffffff
)text" },
    { "pointer64 off 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v4+v0*1+16 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Add64RI v7:usedef #20
  Mov64RI32 v8:def #-1
  Cmovcc64RR #2 v7:usedef v8:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v9:def [v6+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants: 0xffffffffffffffff
)text" },
    { "pointer64 off 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov64RR v6:def v4:use
  Add64RR v6:usedef v0:use
  Mov32RI v7:def #2147483648
  Add64RR v6:usedef v7:use
  Mov64RR v8:def v0:use
  Mov32RI v9:def #2147483652
  Add64RR v8:usedef v9:use
  Mov64RI32 v10:def #-1
  Cmovcc64RR #2 v8:usedef v10:use
  Cmp64RR v8:use v5:use
  trap-if #7 #4
  Mov32RM v11:def [v6+-*1+0 x0 f0 m0 c-]
  return v11:use #0 #0 #0 #0
constants:
register constants: 0x80000000 0x80000004 0xffffffffffffffff
)text" },
    { "pointer64 on sum 16",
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
  Lea64RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Lea64RM v7:def [v4+v6*1+16 x0 f0 m0 c-]
  Mov64RR v8:def v6:use
  Add64RI v8:usedef #20
  Mov64RI32 v9:def #-1
  Cmovcc64RR #2 v8:usedef v9:use
  Cmp64RR v8:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v10:def [v7+-*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "in bounds 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov32RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "in bounds 100",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Lea64RM v4:def [v3+-*1+116 x0 f0 m0 c-]
  Mov32RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  return v5:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "in bounds 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RR v4:def v3:use
  Mov32RI v5:def #2147483648
  Add64RR v4:usedef v5:use
  Mov32RM v6:def [v4+-*1+0 x0 f0 m0 c-]
  return v6:use #0 #0 #0 #0
constants:
register constants: 0x80000000
)text" },
    { "unguarded parameter 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov64RR v7:def v6:use
  Add32RM v7:usedef [v3+v5*1+4 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "unguarded parameter 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov64RR v7:def v6:use
  Add32RM v7:usedef [v3+v5*1+16 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "unguarded sum 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea32RM v5:def [v0+v1*1+0 x0 f0 m0 c-]
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov64RR v7:def v6:use
  Add32RM v7:usedef [v3+v5*1+4 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "guard pointer on 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Lea64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Lea64RM v7:def [v3+v5*1+0 x0 f0 m0 c-]
  Cmp64RR v6:use v4:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v7+-*1+0 x0 f0 m0 c-]
  Lea64RM v9:def [v7+-*1+4 x0 f0 m0 c-]
  Test64RR v7:use v7:use
  Cmovcc64RR #4 v9:usedef v7:use
  Mov64RR v10:def v8:use
  Add32RM v10:usedef [v9+-*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "guard pointer off 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Lea64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Lea64RM v7:def [v3+v5*1+0 x0 f0 m0 c-]
  Cmp64RR v6:use v4:use
  trap-if #7 #4
  Mov32RM v8:def [v7+-*1+0 x0 f0 m0 c-]
  Lea64RM v9:def [v7+-*1+4 x0 f0 m0 c-]
  Mov64RR v10:def v8:use
  Add32RM v10:usedef [v9+-*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "guard clamp on 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  Mov64RR v9:def v8:use
  Add32RM v9:usedef [v3+v7*1+4 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "guard clamp off 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  Mov64RR v9:def v8:use
  Add32RM v9:usedef [v3+v7*1+4 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "clamp address 4",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v5:usedef k0.0
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov64RR v7:def v6:use
  Add32RM v7:usedef [v3+v5*1+4 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp address 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v5:usedef k0.0
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov64RR v7:def v6:use
  Add32RM v7:usedef [v3+v5*1+16 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
