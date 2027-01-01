// Since #576 the interrupt is read at offset 7, its step word's last byte (runtime::Interrupter).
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
    { "table get on",
      R"text(B0:
  entry #1 #2 #3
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
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "table get off",
      R"text(B0:
  entry #1 #2 #3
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
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "table get i64 on",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RR v4:def v0:use
  Shl64RI8 v4:usedef #4
  Lea64RM v5:def [v3+v4*1+0 x0 f0 m0 c-]
  Cmp64RM v0:use [v2+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v5:usedef k0.0
  Mov64RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Test8RR v6:use v6:use
  Setcc8R #4 v7:def
  Movzx32R8 v8:def v7:use
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "table get table 1",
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
    { "call indirect on",
      R"text(B0:
  entry #1 #1 #4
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
  trap-if-subject #3 #6 v3:use
  Cmovcc64RM #3 v6:usedef k0.0
  Mov32RR v7:def v0:use
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Test64RR v8:use v8:use
  trap-if-subject #4 #7 v7:use
  Mov64RM v9:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v10:def [v9+-*1+0 x0 f0 m0 c-]
  Cmp32RM v10:use [v8+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Mov64RR v12:def p0.14:use
  call-dispatched v8:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v13:def #0 #0 #0 #1 #0 #0
  restore-instance-context v12:use
  Mov64RM v14:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v13:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "call indirect off",
      R"text(B0:
  entry #1 #1 #4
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
  trap-if-subject #3 #6 v3:use
  Mov32RR v7:def v0:use
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Test64RR v8:use v8:use
  trap-if-subject #4 #7 v7:use
  Mov64RM v9:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v10:def [v9+-*1+0 x0 f0 m0 c-]
  Cmp32RM v10:use [v8+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Mov64RR v12:def p0.14:use
  call-dispatched v8:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v13:def #0 #0 #0 #1 #0 #0
  restore-instance-context v12:use
  Mov64RM v14:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v13:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "call indirect i64 on",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RR v4:def v0:use
  Shl64RI8 v4:usedef #4
  Lea64RM v5:def [v3+v4*1+0 x0 f0 m0 c-]
  Cmp64RM v0:use [v2+-*1+8 x0 f0 m0 c-]
  trap-if-subject #3 #6 v0:use
  Cmovcc64RM #3 v5:usedef k0.0
  Mov64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Test64RR v6:use v6:use
  trap-if-subject #4 #7 v0:use
  Mov64RM v7:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v8:def [v7+-*1+0 x0 f0 m0 c-]
  Cmp32RM v8:use [v6+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Mov64RR v10:def p0.14:use
  call-dispatched v6:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v11:def #0 #0 #0 #1 #1 #0
  restore-instance-context v10:use
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v11:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "call ref on",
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
    { "call ref off",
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
    { "call ref nullable on",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  branch v0:use L2 L3
B2:
  Mov64RM v3:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v4:usedef #32
  Or64RI v4:usedef #1
  Jmp L4
B3:
  Mov32RI v2:def #768
  Jmp L4
B4:
  Mov64RM v6:def [p0.15+-*1+56 x0 f0 m0 c-]
  Test8RR v5:use v5:use
  trap-if #4 #9
  Mov64RR v7:def v5:use
  Shr64RI8 v7:usedef #32
  Lea64RM v8:def [-+v7*4+0 x0 f0 m0 c-]
  Lea64RM v9:def [v6+v8*8+0 x0 f0 m0 c-]
  Cmp32RM v7:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v9:usedef k0.0
  Mov64RR v10:def p0.14:use
  call-dispatched v9:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v11:def #0 #0 #0 #1 #0 #0
  restore-instance-context v10:use
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v11:use #0 #0 #0 #0
constants: 0x0
register constants: 0x300
)text" },
    { "call ref nullable off",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  branch v0:use L2 L3
B2:
  Mov64RM v3:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v4:usedef #32
  Or64RI v4:usedef #1
  Jmp L4
B3:
  Mov32RI v2:def #768
  Jmp L4
B4:
  Mov64RM v6:def [p0.15+-*1+56 x0 f0 m0 c-]
  Test8RR v5:use v5:use
  trap-if #4 #9
  Mov64RR v7:def v5:use
  Shr64RI8 v7:usedef #32
  Lea64RM v8:def [-+v7*4+0 x0 f0 m0 c-]
  Lea64RM v9:def [v6+v8*8+0 x0 f0 m0 c-]
  Mov64RR v10:def p0.14:use
  call-dispatched v9:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v11:def #0 #0 #0 #1 #0 #0
  restore-instance-context v10:use
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v11:use #0 #0 #0 #0
constants:
register constants: 0x300
)text" },
    { "array i32 on",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #3
  Mov64RR v3:def v2:use
  Mov64RR v4:def v3:use
  Shl64RI8 v4:usedef #2
  Lea64RM v5:def [v4+-*1+23 x0 f0 m0 c-]
  Mov64RR v6:def v5:use
  And64RI8 v6:usedef #-8
  Mov32RI v7:def #65544
  Mov64RR v8:def v6:use
  Mov64RR v9:def v7:use
  Cmp32RI8 v2:use #64
  Cmovcc64RR #7 v8:usedef v9:use
  Mov64RM v10:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+24 x0 f0 m0 c-]
  Mov64RR v12:def v11:use
  Add64RR v12:usedef v8:use
  Mov64RR v13:def v8:use
  Add64RI v13:usedef #63
  Shr64RI8 v13:usedef #6
  Cmp64RM v12:use [v10+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v14:def
  Movzx32R8 v15:def v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v13:use
  Setcc8R #3 v17:def
  Movzx32R8 v18:def v17:use
  Mov64RM v19:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v20:def [v19+-*1+7 x0 f0 m0 c-]
  Test32RR v20:use v20:use
  Setcc8R #4 v21:def
  Movzx32R8 v22:def v21:use
  And32RR v15:usedef v18:use
  And32RR v15:usedef v22:use
  Mov64RR v23:def v11:use
  Shl64RI8 v23:usedef #32
  Or64RI v23:usedef #1797
  Mov64RR v24:def v16:use
  Sub64RR v24:usedef v13:use
  Test32RR v15:use v15:use
  Cmovcc64RM #4 v23:usedef k0.0
  Cmovcc64RR #4 v12:usedef v11:use
  Cmovcc64RR #4 v24:usedef v16:use
  Mov64MR [v10+-*1+24 x0 f0 m0 c-] v12:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v24:use
  compare-branch #70 #4 v23:use v23:use L2 L3
B2:
  Mov64RM v49:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v49+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v49+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+16 x0 f0 m0 c-] v2:use
  Mov32RI v50:def #545
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #26 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L7
B3:
  Mov64RM v25:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+0 x0 f0 m0 c-]
  Mov32RM v27:def [v25+-*1+8 x0 f0 m0 c-]
  Mov64RM v28:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v30:def [v29+-*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v23:use
  Shr64RI8 v31:usedef #32
  Mov32RR v32:def v31:use
  Sub32RR v32:usedef v27:use
  Lea64RM v33:def [v32+-*1+4 x0 f0 m0 c-]
  Cmp64RR v33:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+0 x0 f0 m0 c-] v30:use
  Lea64RM v34:def [v32+-*1+12 x0 f0 m0 c-]
  Cmp64RR v34:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+8 x0 f0 m0 c-] v2:use
  Mov32RI v35:def #0
  Jmp L4
B4:
  compare-branch #63 #2 v36:use #3 L5 L6
B5:
  Mov64RM v37:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+0 x0 f0 m0 c-]
  Mov32RM v39:def [v37+-*1+8 x0 f0 m0 c-]
  Mov64RM v40:def [v37+-*1+16 x0 f0 m0 c-]
  Mov64RR v41:def v23:use
  Shr64RI8 v41:usedef #32
  Mov32RR v42:def v41:use
  Sub32RR v42:usedef v39:use
  Lea64RM v43:def [v42+-*1+16 x0 f0 m0 c-]
  Cmp64RR v43:use v40:use
  trap-if #7 #28
  Mov32RM v44:def [v38+v41*1+8 x0 f0 m0 c-]
  Mov32RR v45:def v36:use
  Cmp32RR v45:use v44:use
  trap-if #3 #23
  Cmovcc64RM #3 v45:usedef k0.0
  Lea64RM v46:def [v42+v45*4+20 x0 f0 m0 c-]
  Cmp64RR v46:use v40:use
  trap-if #7 #28
  Lea64RM v47:def [v38+v45*4+0 x0 f0 m0 c-]
  Mov32MR [v47+v41*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v48:def [v36+-*1+1 x0 f0 m0 c-]
  Jmp L4
B6:
  Jmp L7
B7:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v57:use v57:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v57:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Mov32RR v67:def v0:use
  Cmp32RR v67:use v66:use
  trap-if #3 #23
  Cmovcc64RM #3 v67:usedef k0.0
  Lea64RM v68:def [v64+v67*4+20 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Lea64RM v69:def [v60+v67*4+0 x0 f0 m0 c-]
  Mov32RM v70:def [v69+v63*1+16 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v70:use #0 #0 #0 #0
constants: 0x0
register constants: 0x3 0x10008 0x0 0x221 0x0 0x0
)text" },
    { "array i32 off",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #3
  Mov64RR v3:def v2:use
  Mov64RR v4:def v3:use
  Shl64RI8 v4:usedef #2
  Lea64RM v5:def [v4+-*1+23 x0 f0 m0 c-]
  Mov64RR v6:def v5:use
  And64RI8 v6:usedef #-8
  Mov32RI v7:def #65544
  Mov64RR v8:def v6:use
  Mov64RR v9:def v7:use
  Cmp32RI8 v2:use #64
  Cmovcc64RR #7 v8:usedef v9:use
  Mov64RM v10:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+24 x0 f0 m0 c-]
  Mov64RR v12:def v11:use
  Add64RR v12:usedef v8:use
  Mov64RR v13:def v8:use
  Add64RI v13:usedef #63
  Shr64RI8 v13:usedef #6
  Cmp64RM v12:use [v10+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v14:def
  Movzx32R8 v15:def v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v13:use
  Setcc8R #3 v17:def
  Movzx32R8 v18:def v17:use
  Mov64RM v19:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v20:def [v19+-*1+7 x0 f0 m0 c-]
  Test32RR v20:use v20:use
  Setcc8R #4 v21:def
  Movzx32R8 v22:def v21:use
  And32RR v15:usedef v18:use
  And32RR v15:usedef v22:use
  Mov64RR v23:def v11:use
  Shl64RI8 v23:usedef #32
  Or64RI v23:usedef #1797
  Mov64RR v24:def v16:use
  Sub64RR v24:usedef v13:use
  Test32RR v15:use v15:use
  Cmovcc64RM #4 v23:usedef k0.0
  Cmovcc64RR #4 v12:usedef v11:use
  Cmovcc64RR #4 v24:usedef v16:use
  Mov64MR [v10+-*1+24 x0 f0 m0 c-] v12:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v24:use
  compare-branch #70 #4 v23:use v23:use L2 L3
B2:
  Mov64RM v49:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v49+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v49+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+16 x0 f0 m0 c-] v2:use
  Mov32RI v50:def #545
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #26 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L7
B3:
  Mov64RM v25:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+0 x0 f0 m0 c-]
  Mov32RM v27:def [v25+-*1+8 x0 f0 m0 c-]
  Mov64RM v28:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v30:def [v29+-*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v23:use
  Shr64RI8 v31:usedef #32
  Mov32RR v32:def v31:use
  Sub32RR v32:usedef v27:use
  Lea64RM v33:def [v32+-*1+4 x0 f0 m0 c-]
  Cmp64RR v33:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+0 x0 f0 m0 c-] v30:use
  Lea64RM v34:def [v32+-*1+12 x0 f0 m0 c-]
  Cmp64RR v34:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+8 x0 f0 m0 c-] v2:use
  Mov32RI v35:def #0
  Jmp L4
B4:
  compare-branch #63 #2 v36:use #3 L5 L6
B5:
  Mov64RM v37:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+0 x0 f0 m0 c-]
  Mov32RM v39:def [v37+-*1+8 x0 f0 m0 c-]
  Mov64RM v40:def [v37+-*1+16 x0 f0 m0 c-]
  Mov64RR v41:def v23:use
  Shr64RI8 v41:usedef #32
  Mov32RR v42:def v41:use
  Sub32RR v42:usedef v39:use
  Lea64RM v43:def [v42+-*1+16 x0 f0 m0 c-]
  Cmp64RR v43:use v40:use
  trap-if #7 #28
  Mov32RM v44:def [v38+v41*1+8 x0 f0 m0 c-]
  Mov32RR v45:def v36:use
  Cmp32RR v45:use v44:use
  trap-if #3 #23
  Lea64RM v46:def [v42+v45*4+20 x0 f0 m0 c-]
  Cmp64RR v46:use v40:use
  trap-if #7 #28
  Lea64RM v47:def [v38+v45*4+0 x0 f0 m0 c-]
  Mov32MR [v47+v41*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v48:def [v36+-*1+1 x0 f0 m0 c-]
  Jmp L4
B6:
  Jmp L7
B7:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v57:use v57:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v57:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Mov32RR v67:def v0:use
  Cmp32RR v67:use v66:use
  trap-if #3 #23
  Lea64RM v68:def [v64+v67*4+20 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Lea64RM v69:def [v60+v67*4+0 x0 f0 m0 c-]
  Mov32RM v70:def [v69+v63*1+16 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v70:use #0 #0 #0 #0
constants: 0x0
register constants: 0x3 0x10008 0x0 0x221 0x0 0x0
)text" },
    { "array i8 on",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #3
  Mov64RR v3:def v2:use
  Lea64RM v4:def [v3+-*1+23 x0 f0 m0 c-]
  Mov64RR v5:def v4:use
  And64RI8 v5:usedef #-8
  Mov32RI v6:def #65544
  Mov64RR v7:def v5:use
  Mov64RR v8:def v6:use
  Cmp32RI8 v2:use #64
  Cmovcc64RR #7 v7:usedef v8:use
  Mov64RM v9:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v10:def [v9+-*1+24 x0 f0 m0 c-]
  Mov64RR v11:def v10:use
  Add64RR v11:usedef v7:use
  Mov64RR v12:def v7:use
  Add64RI v12:usedef #63
  Shr64RI8 v12:usedef #6
  Cmp64RM v11:use [v9+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v13:def
  Movzx32R8 v14:def v13:use
  Mov64RM v15:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v15:use v12:use
  Setcc8R #3 v16:def
  Movzx32R8 v17:def v16:use
  Mov64RM v18:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v19:def [v18+-*1+7 x0 f0 m0 c-]
  Test32RR v19:use v19:use
  Setcc8R #4 v20:def
  Movzx32R8 v21:def v20:use
  And32RR v14:usedef v17:use
  And32RR v14:usedef v21:use
  Mov64RR v22:def v10:use
  Shl64RI8 v22:usedef #32
  Or64RI v22:usedef #1797
  Mov64RR v23:def v15:use
  Sub64RR v23:usedef v12:use
  Test32RR v14:use v14:use
  Cmovcc64RM #4 v22:usedef k0.0
  Cmovcc64RR #4 v11:usedef v10:use
  Cmovcc64RR #4 v23:usedef v15:use
  Mov64MR [v9+-*1+24 x0 f0 m0 c-] v11:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v23:use
  compare-branch #70 #4 v22:use v22:use L2 L3
B2:
  Mov64RM v48:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v48+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v48+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v48+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v48+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v48+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v48+-*1+16 x0 f0 m0 c-] v2:use
  Mov32RI v49:def #545
  Mov32RI v50:def #0
  Mov32RI v51:def #0
  Mov64RR v52:def p0.15:use
  Mov64RR v53:def p0.14:use
  call-stub #26 v52:use v53:use v49:use v50:use v51:use #0 ? v54:def v55:def
  Test64RR v54:use v54:use
  trap-if-pending #5
  Jmp L7
B3:
  Mov64RM v24:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v25:def [v24+-*1+0 x0 f0 m0 c-]
  Mov32RM v26:def [v24+-*1+8 x0 f0 m0 c-]
  Mov64RM v27:def [v24+-*1+16 x0 f0 m0 c-]
  Mov64RM v28:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v29:def [v28+-*1+0 x0 f0 m0 c-]
  Mov64RR v30:def v22:use
  Shr64RI8 v30:usedef #32
  Mov32RR v31:def v30:use
  Sub32RR v31:usedef v26:use
  Lea64RM v32:def [v31+-*1+4 x0 f0 m0 c-]
  Cmp64RR v32:use v27:use
  trap-if #7 #28
  Mov32MR [v25+v30*1+0 x0 f0 m0 c-] v29:use
  Lea64RM v33:def [v31+-*1+12 x0 f0 m0 c-]
  Cmp64RR v33:use v27:use
  trap-if #7 #28
  Mov32MR [v25+v30*1+8 x0 f0 m0 c-] v2:use
  Mov32RI v34:def #0
  Jmp L4
B4:
  compare-branch #63 #2 v35:use #3 L5 L6
B5:
  Mov64RM v36:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov32RM v38:def [v36+-*1+8 x0 f0 m0 c-]
  Mov64RM v39:def [v36+-*1+16 x0 f0 m0 c-]
  Mov64RR v40:def v22:use
  Shr64RI8 v40:usedef #32
  Mov32RR v41:def v40:use
  Sub32RR v41:usedef v38:use
  Lea64RM v42:def [v41+-*1+16 x0 f0 m0 c-]
  Cmp64RR v42:use v39:use
  trap-if #7 #28
  Mov32RM v43:def [v37+v40*1+8 x0 f0 m0 c-]
  Mov32RR v44:def v35:use
  Cmp32RR v44:use v43:use
  trap-if #3 #23
  Cmovcc64RM #3 v44:usedef k0.0
  Lea64RM v45:def [v41+v44*1+17 x0 f0 m0 c-]
  Cmp64RR v45:use v39:use
  trap-if #7 #28
  Lea64RM v46:def [v37+v44*1+0 x0 f0 m0 c-]
  Mov8MR [v46+v40*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v47:def [v35+-*1+1 x0 f0 m0 c-]
  Jmp L4
B6:
  Jmp L7
B7:
  Mov64RM v57:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v56:use v56:use
  trap-if #4 #25
  Mov64RM v58:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+0 x0 f0 m0 c-]
  Mov32RM v60:def [v58+-*1+8 x0 f0 m0 c-]
  Mov64RM v61:def [v58+-*1+16 x0 f0 m0 c-]
  Mov64RR v62:def v56:use
  Shr64RI8 v62:usedef #32
  Mov32RR v63:def v62:use
  Sub32RR v63:usedef v60:use
  Lea64RM v64:def [v63+-*1+16 x0 f0 m0 c-]
  Cmp64RR v64:use v61:use
  trap-if #7 #28
  Mov32RM v65:def [v59+v62*1+8 x0 f0 m0 c-]
  Mov32RR v66:def v0:use
  Cmp32RR v66:use v65:use
  trap-if #3 #23
  Cmovcc64RM #3 v66:usedef k0.0
  Lea64RM v67:def [v63+v66*1+17 x0 f0 m0 c-]
  Cmp64RR v67:use v61:use
  trap-if #7 #28
  Lea64RM v68:def [v59+v66*1+0 x0 f0 m0 c-]
  Movzx32M8 v69:def [v68+v62*1+16 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v69:use #0 #0 #0 #0
constants: 0x0
register constants: 0x3 0x10008 0x0 0x221 0x0 0x0
)text" },
    { "array i64 on",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #5
  Mov32RI v3:def #3
  Mov64RR v4:def v3:use
  Mov64RR v5:def v4:use
  Shl64RI8 v5:usedef #3
  Lea64RM v6:def [v5+-*1+16 x0 f0 m0 c-]
  Mov32RI v7:def #65544
  Mov64RR v8:def v6:use
  Mov64RR v9:def v7:use
  Cmp32RI8 v3:use #64
  Cmovcc64RR #7 v8:usedef v9:use
  Mov64RM v10:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+24 x0 f0 m0 c-]
  Mov64RR v12:def v11:use
  Add64RR v12:usedef v8:use
  Mov64RR v13:def v8:use
  Add64RI v13:usedef #63
  Shr64RI8 v13:usedef #6
  Cmp64RM v12:use [v10+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v14:def
  Movzx32R8 v15:def v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v13:use
  Setcc8R #3 v17:def
  Movzx32R8 v18:def v17:use
  Mov64RM v19:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v20:def [v19+-*1+7 x0 f0 m0 c-]
  Test32RR v20:use v20:use
  Setcc8R #4 v21:def
  Movzx32R8 v22:def v21:use
  And32RR v15:usedef v18:use
  And32RR v15:usedef v22:use
  Mov64RR v23:def v11:use
  Shl64RI8 v23:usedef #32
  Or64RI v23:usedef #1797
  Mov64RR v24:def v16:use
  Sub64RR v24:usedef v13:use
  Test32RR v15:use v15:use
  Cmovcc64RM #4 v23:usedef k0.0
  Cmovcc64RR #4 v12:usedef v11:use
  Cmovcc64RR #4 v24:usedef v16:use
  Mov64MR [v10+-*1+24 x0 f0 m0 c-] v12:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v24:use
  compare-branch #70 #4 v23:use v23:use L2 L3
B2:
  Mov64RM v49:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v49+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+8 x0 f0 m0 c-] #0
  Mov64MR [v49+-*1+0 x0 f0 m0 c-] v2:use
  Mov64MI32 [v49+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+16 x0 f0 m0 c-] v3:use
  Mov32RI v50:def #545
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #26 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L7
B3:
  Mov64RM v25:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+0 x0 f0 m0 c-]
  Mov32RM v27:def [v25+-*1+8 x0 f0 m0 c-]
  Mov64RM v28:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v30:def [v29+-*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v23:use
  Shr64RI8 v31:usedef #32
  Mov32RR v32:def v31:use
  Sub32RR v32:usedef v27:use
  Lea64RM v33:def [v32+-*1+4 x0 f0 m0 c-]
  Cmp64RR v33:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+0 x0 f0 m0 c-] v30:use
  Lea64RM v34:def [v32+-*1+12 x0 f0 m0 c-]
  Cmp64RR v34:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+8 x0 f0 m0 c-] v3:use
  Mov32RI v35:def #0
  Jmp L4
B4:
  compare-branch #63 #2 v36:use #3 L5 L6
B5:
  Mov64RM v37:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+0 x0 f0 m0 c-]
  Mov32RM v39:def [v37+-*1+8 x0 f0 m0 c-]
  Mov64RM v40:def [v37+-*1+16 x0 f0 m0 c-]
  Mov64RR v41:def v23:use
  Shr64RI8 v41:usedef #32
  Mov32RR v42:def v41:use
  Sub32RR v42:usedef v39:use
  Lea64RM v43:def [v42+-*1+16 x0 f0 m0 c-]
  Cmp64RR v43:use v40:use
  trap-if #7 #28
  Mov32RM v44:def [v38+v41*1+8 x0 f0 m0 c-]
  Mov32RR v45:def v36:use
  Cmp32RR v45:use v44:use
  trap-if #3 #23
  Cmovcc64RM #3 v45:usedef k0.0
  Lea64RM v46:def [v42+v45*8+24 x0 f0 m0 c-]
  Cmp64RR v46:use v40:use
  trap-if #7 #28
  Lea64RM v47:def [v38+v45*8+0 x0 f0 m0 c-]
  Mov64MR [v47+v41*1+16 x0 f0 m0 c-] v2:use
  Lea32RM v48:def [v36+-*1+1 x0 f0 m0 c-]
  Jmp L4
B6:
  Jmp L7
B7:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v57:use v57:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v57:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Mov32RR v67:def v0:use
  Cmp32RR v67:use v66:use
  trap-if #3 #23
  Cmovcc64RM #3 v67:usedef k0.0
  Lea64RM v68:def [v64+v67*8+24 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Lea64RM v69:def [v60+v67*8+0 x0 f0 m0 c-]
  Mov64RM v70:def [v69+v63*1+16 x0 f0 m0 c-]
  Mov32RR v71:def v70:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v71:use #0 #0 #0 #0
constants: 0x0
register constants: 0x5 0x3 0x10008 0x0 0x221 0x0 0x0
)text" },
    { "array v128 on",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v2:def #8589934593 #17179869187
  Mov32RI v3:def #3
  Mov64RR v4:def v3:use
  Mov64RR v5:def v4:use
  Shl64RI8 v5:usedef #4
  Lea64RM v6:def [v5+-*1+16 x0 f0 m0 c-]
  Mov32RI v7:def #65544
  Mov64RR v8:def v6:use
  Mov64RR v9:def v7:use
  Cmp32RI8 v3:use #64
  Cmovcc64RR #7 v8:usedef v9:use
  Mov64RM v10:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+24 x0 f0 m0 c-]
  Mov64RR v12:def v11:use
  Add64RR v12:usedef v8:use
  Mov64RR v13:def v8:use
  Add64RI v13:usedef #63
  Shr64RI8 v13:usedef #6
  Cmp64RM v12:use [v10+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v14:def
  Movzx32R8 v15:def v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v13:use
  Setcc8R #3 v17:def
  Movzx32R8 v18:def v17:use
  Mov64RM v19:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v20:def [v19+-*1+7 x0 f0 m0 c-]
  Test32RR v20:use v20:use
  Setcc8R #4 v21:def
  Movzx32R8 v22:def v21:use
  And32RR v15:usedef v18:use
  And32RR v15:usedef v22:use
  Mov64RR v23:def v11:use
  Shl64RI8 v23:usedef #32
  Or64RI v23:usedef #1797
  Mov64RR v24:def v16:use
  Sub64RR v24:usedef v13:use
  Test32RR v15:use v15:use
  Cmovcc64RM #4 v23:usedef k0.0
  Cmovcc64RR #4 v12:usedef v11:use
  Cmovcc64RR #4 v24:usedef v16:use
  Mov64MR [v10+-*1+24 x0 f0 m0 c-] v12:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v24:use
  compare-branch #70 #4 v23:use v23:use L2 L3
B2:
  Mov64RM v49:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v49+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+8 x0 f0 m0 c-] #0
  MovdquMR [v49+-*1+0 x0 f0 m0 c-] v2:use
  Mov64MI32 [v49+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+16 x0 f0 m0 c-] v3:use
  Mov32RI v50:def #545
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #26 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L7
B3:
  Mov64RM v25:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+0 x0 f0 m0 c-]
  Mov32RM v27:def [v25+-*1+8 x0 f0 m0 c-]
  Mov64RM v28:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v30:def [v29+-*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v23:use
  Shr64RI8 v31:usedef #32
  Mov32RR v32:def v31:use
  Sub32RR v32:usedef v27:use
  Lea64RM v33:def [v32+-*1+4 x0 f0 m0 c-]
  Cmp64RR v33:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+0 x0 f0 m0 c-] v30:use
  Lea64RM v34:def [v32+-*1+12 x0 f0 m0 c-]
  Cmp64RR v34:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+8 x0 f0 m0 c-] v3:use
  Mov32RI v35:def #0
  Jmp L4
B4:
  compare-branch #63 #2 v36:use #3 L5 L6
B5:
  Mov64RM v37:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+0 x0 f0 m0 c-]
  Mov32RM v39:def [v37+-*1+8 x0 f0 m0 c-]
  Mov64RM v40:def [v37+-*1+16 x0 f0 m0 c-]
  Mov64RR v41:def v23:use
  Shr64RI8 v41:usedef #32
  Mov32RR v42:def v41:use
  Sub32RR v42:usedef v39:use
  Lea64RM v43:def [v42+-*1+16 x0 f0 m0 c-]
  Cmp64RR v43:use v40:use
  trap-if #7 #28
  Mov32RM v44:def [v38+v41*1+8 x0 f0 m0 c-]
  Mov32RR v45:def v36:use
  Cmp32RR v45:use v44:use
  trap-if #3 #23
  Cmovcc64RM #3 v45:usedef k0.0
  Shl64RI8 v45:usedef #4
  Lea64RM v46:def [v42+v45*1+32 x0 f0 m0 c-]
  Cmp64RR v46:use v40:use
  trap-if #7 #28
  Lea64RM v47:def [v38+v45*1+0 x0 f0 m0 c-]
  MovdquMR [v47+v41*1+16 x0 f0 m0 c-] v2:use
  Lea32RM v48:def [v36+-*1+1 x0 f0 m0 c-]
  Jmp L4
B6:
  Jmp L7
B7:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v57:use v57:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v57:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Mov32RR v67:def v0:use
  Cmp32RR v67:use v66:use
  trap-if #3 #23
  Cmovcc64RM #3 v67:usedef k0.0
  Shl64RI8 v67:usedef #4
  Lea64RM v68:def [v64+v67*1+32 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Lea64RM v69:def [v60+v67*1+0 x0 f0 m0 c-]
  MovdquRM v70:def [v69+v63*1+16 x0 f0 m0 c-]
  MovdRX v71:def v70:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v71:use #0 #0 #0 #0
constants: 0x0
register constants: 0x3 0x10008 0x0 0x221 0x0 0x0
)text" },
    { "array v128 off",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  load-vector-constant v2:def #8589934593 #17179869187
  Mov32RI v3:def #3
  Mov64RR v4:def v3:use
  Mov64RR v5:def v4:use
  Shl64RI8 v5:usedef #4
  Lea64RM v6:def [v5+-*1+16 x0 f0 m0 c-]
  Mov32RI v7:def #65544
  Mov64RR v8:def v6:use
  Mov64RR v9:def v7:use
  Cmp32RI8 v3:use #64
  Cmovcc64RR #7 v8:usedef v9:use
  Mov64RM v10:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+24 x0 f0 m0 c-]
  Mov64RR v12:def v11:use
  Add64RR v12:usedef v8:use
  Mov64RR v13:def v8:use
  Add64RI v13:usedef #63
  Shr64RI8 v13:usedef #6
  Cmp64RM v12:use [v10+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v14:def
  Movzx32R8 v15:def v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v13:use
  Setcc8R #3 v17:def
  Movzx32R8 v18:def v17:use
  Mov64RM v19:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v20:def [v19+-*1+7 x0 f0 m0 c-]
  Test32RR v20:use v20:use
  Setcc8R #4 v21:def
  Movzx32R8 v22:def v21:use
  And32RR v15:usedef v18:use
  And32RR v15:usedef v22:use
  Mov64RR v23:def v11:use
  Shl64RI8 v23:usedef #32
  Or64RI v23:usedef #1797
  Mov64RR v24:def v16:use
  Sub64RR v24:usedef v13:use
  Test32RR v15:use v15:use
  Cmovcc64RM #4 v23:usedef k0.0
  Cmovcc64RR #4 v12:usedef v11:use
  Cmovcc64RR #4 v24:usedef v16:use
  Mov64MR [v10+-*1+24 x0 f0 m0 c-] v12:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v24:use
  compare-branch #70 #4 v23:use v23:use L2 L3
B2:
  Mov64RM v49:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v49+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+8 x0 f0 m0 c-] #0
  MovdquMR [v49+-*1+0 x0 f0 m0 c-] v2:use
  Mov64MI32 [v49+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v49+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v49+-*1+16 x0 f0 m0 c-] v3:use
  Mov32RI v50:def #545
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #26 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L7
B3:
  Mov64RM v25:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+0 x0 f0 m0 c-]
  Mov32RM v27:def [v25+-*1+8 x0 f0 m0 c-]
  Mov64RM v28:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v30:def [v29+-*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v23:use
  Shr64RI8 v31:usedef #32
  Mov32RR v32:def v31:use
  Sub32RR v32:usedef v27:use
  Lea64RM v33:def [v32+-*1+4 x0 f0 m0 c-]
  Cmp64RR v33:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+0 x0 f0 m0 c-] v30:use
  Lea64RM v34:def [v32+-*1+12 x0 f0 m0 c-]
  Cmp64RR v34:use v28:use
  trap-if #7 #28
  Mov32MR [v26+v31*1+8 x0 f0 m0 c-] v3:use
  Mov32RI v35:def #0
  Jmp L4
B4:
  compare-branch #63 #2 v36:use #3 L5 L6
B5:
  Mov64RM v37:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+0 x0 f0 m0 c-]
  Mov32RM v39:def [v37+-*1+8 x0 f0 m0 c-]
  Mov64RM v40:def [v37+-*1+16 x0 f0 m0 c-]
  Mov64RR v41:def v23:use
  Shr64RI8 v41:usedef #32
  Mov32RR v42:def v41:use
  Sub32RR v42:usedef v39:use
  Lea64RM v43:def [v42+-*1+16 x0 f0 m0 c-]
  Cmp64RR v43:use v40:use
  trap-if #7 #28
  Mov32RM v44:def [v38+v41*1+8 x0 f0 m0 c-]
  Mov32RR v45:def v36:use
  Cmp32RR v45:use v44:use
  trap-if #3 #23
  Shl64RI8 v45:usedef #4
  Lea64RM v46:def [v42+v45*1+32 x0 f0 m0 c-]
  Cmp64RR v46:use v40:use
  trap-if #7 #28
  Lea64RM v47:def [v38+v45*1+0 x0 f0 m0 c-]
  MovdquMR [v47+v41*1+16 x0 f0 m0 c-] v2:use
  Lea32RM v48:def [v36+-*1+1 x0 f0 m0 c-]
  Jmp L4
B6:
  Jmp L7
B7:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v57:use v57:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v57:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Mov32RR v67:def v0:use
  Cmp32RR v67:use v66:use
  trap-if #3 #23
  Shl64RI8 v67:usedef #4
  Lea64RM v68:def [v64+v67*1+32 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Lea64RM v69:def [v60+v67*1+0 x0 f0 m0 c-]
  MovdquRM v70:def [v69+v63*1+16 x0 f0 m0 c-]
  MovdRX v71:def v70:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v71:use #0 #0 #0 #0
constants: 0x0
register constants: 0x3 0x10008 0x0 0x221 0x0 0x0
)text" },
    { "atomic offset 0",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-4 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Mov32RM v8:def [v3+v7*1+0 x0 f0 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic offset 6",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea32RM v6:def [v0+-*1+2 x0 f0 m0 c-]
  Test32RI v6:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Lea64RM v8:def [v7+-*1+6 x0 f0 m0 c-]
  Cmp64RR v8:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v3+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic i64 offset 13",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-8 x0 f0 m0 c-]
  Lea32RM v6:def [v0+-*1+5 x0 f0 m0 c-]
  Test32RI v6:use #7
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Lea64RM v8:def [v7+-*1+13 x0 f0 m0 c-]
  Cmp64RR v8:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RM v9:def [v3+v8*1+0 x0 f0 m0 c-]
  Mov32RR v10:def v9:use
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic byte offset 3",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-1 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Lea64RM v7:def [v6+-*1+3 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v7:usedef k0.0
  Movzx32M8 v8:def [v3+v7*1+0 x0 f0 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
