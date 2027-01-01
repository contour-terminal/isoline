// Since #576 the interrupt is read at offset 7, its step word's last byte (runtime::Interrupter).
    { "loads on",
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
  Lea64RM v6:def [v4+-*1+-2 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-8 x0 f0 m0 c-]
  Lea64RM v9:def [v4+-*1+-16 x0 f0 m0 c-]
  Mov32RR v10:def v0:use
  Mov64RR v11:def v10:use
  Cmp64RR v11:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  Mov32RM v12:def [v3+v11*1+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+-*1+16 x0 f0 m0 c-]
  Cmp64RR v13:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov32RM v14:def [v3+v13*1+0 x0 f0 m0 c-]
  Lea64RM v15:def [v10+-*1+8 x0 f0 m0 c-]
  Cmp64RR v15:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Mov64RM v16:def [v3+v15*1+0 x0 f0 m0 c-]
  Mov64RR v17:def v10:use
  Cmp64RR v17:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v17:usedef k0.0
  MovssRM v18:def [v3+v17*1+0 x0 f0 m0 c-]
  Mov64RR v19:def v10:use
  Cmp64RR v19:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  MovsdRM v20:def [v3+v19*1+0 x0 f0 m0 c-]
  Mov64RR v21:def v10:use
  Cmp64RR v21:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v21:usedef k0.0
  Movsx32M8 v22:def [v3+v21*1+0 x0 f0 m0 c-]
  Mov64RR v23:def v10:use
  Cmp64RR v23:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  Movzx32M8 v24:def [v3+v23*1+0 x0 f0 m0 c-]
  Mov64RR v25:def v10:use
  Cmp64RR v25:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v25:usedef k0.0
  Movsx32M16 v26:def [v3+v25*1+0 x0 f0 m0 c-]
  Mov64RR v27:def v10:use
  Cmp64RR v27:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v27:usedef k0.0
  Movzx32M16 v28:def [v3+v27*1+0 x0 f0 m0 c-]
  Mov64RR v29:def v10:use
  Cmp64RR v29:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v29:usedef k0.0
  Movsx64M8 v30:def [v3+v29*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v10:use
  Cmp64RR v31:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v31:usedef k0.0
  Movzx32M8 v32:def [v3+v31*1+0 x0 f0 m0 c-]
  Mov64RR v33:def v10:use
  Cmp64RR v33:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  Movsx64M16 v34:def [v3+v33*1+0 x0 f0 m0 c-]
  Mov64RR v35:def v10:use
  Cmp64RR v35:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v35:usedef k0.0
  Movzx32M16 v36:def [v3+v35*1+0 x0 f0 m0 c-]
  Mov64RR v37:def v10:use
  Cmp64RR v37:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v37:usedef k0.0
  Movsxd64M32 v38:def [v3+v37*1+0 x0 f0 m0 c-]
  Mov64RR v39:def v10:use
  Cmp64RR v39:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v39:usedef k0.0
  Mov32RM v40:def [v3+v39*1+0 x0 f0 m0 c-]
  Lea64RM v41:def [v10+-*1+4096 x0 f0 m0 c-]
  Cmp64RR v41:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v41:usedef k0.0
  MovdquRM v42:def [v3+v41*1+0 x0 f0 m0 c-]
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "loads off",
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
  Lea64RM v6:def [v4+-*1+-2 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-8 x0 f0 m0 c-]
  Lea64RM v9:def [v4+-*1+-16 x0 f0 m0 c-]
  Mov32RR v10:def v0:use
  Mov64RR v11:def v10:use
  Cmp64RR v11:use v7:use
  trap-if #7 #4
  Mov32RM v12:def [v3+v11*1+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+-*1+16 x0 f0 m0 c-]
  Cmp64RR v13:use v7:use
  trap-if #7 #4
  Mov32RM v14:def [v3+v13*1+0 x0 f0 m0 c-]
  Lea64RM v15:def [v10+-*1+8 x0 f0 m0 c-]
  Cmp64RR v15:use v8:use
  trap-if #7 #4
  Mov64RM v16:def [v3+v15*1+0 x0 f0 m0 c-]
  Mov64RR v17:def v10:use
  Cmp64RR v17:use v7:use
  trap-if #7 #4
  MovssRM v18:def [v3+v17*1+0 x0 f0 m0 c-]
  Mov64RR v19:def v10:use
  Cmp64RR v19:use v8:use
  trap-if #7 #4
  MovsdRM v20:def [v3+v19*1+0 x0 f0 m0 c-]
  Mov64RR v21:def v10:use
  Cmp64RR v21:use v5:use
  trap-if #7 #4
  Movsx32M8 v22:def [v3+v21*1+0 x0 f0 m0 c-]
  Mov64RR v23:def v10:use
  Cmp64RR v23:use v5:use
  trap-if #7 #4
  Movzx32M8 v24:def [v3+v23*1+0 x0 f0 m0 c-]
  Mov64RR v25:def v10:use
  Cmp64RR v25:use v6:use
  trap-if #7 #4
  Movsx32M16 v26:def [v3+v25*1+0 x0 f0 m0 c-]
  Mov64RR v27:def v10:use
  Cmp64RR v27:use v6:use
  trap-if #7 #4
  Movzx32M16 v28:def [v3+v27*1+0 x0 f0 m0 c-]
  Mov64RR v29:def v10:use
  Cmp64RR v29:use v5:use
  trap-if #7 #4
  Movsx64M8 v30:def [v3+v29*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v10:use
  Cmp64RR v31:use v5:use
  trap-if #7 #4
  Movzx32M8 v32:def [v3+v31*1+0 x0 f0 m0 c-]
  Mov64RR v33:def v10:use
  Cmp64RR v33:use v6:use
  trap-if #7 #4
  Movsx64M16 v34:def [v3+v33*1+0 x0 f0 m0 c-]
  Mov64RR v35:def v10:use
  Cmp64RR v35:use v6:use
  trap-if #7 #4
  Movzx32M16 v36:def [v3+v35*1+0 x0 f0 m0 c-]
  Mov64RR v37:def v10:use
  Cmp64RR v37:use v7:use
  trap-if #7 #4
  Movsxd64M32 v38:def [v3+v37*1+0 x0 f0 m0 c-]
  Mov64RR v39:def v10:use
  Cmp64RR v39:use v7:use
  trap-if #7 #4
  Mov32RM v40:def [v3+v39*1+0 x0 f0 m0 c-]
  Lea64RM v41:def [v10+-*1+4096 x0 f0 m0 c-]
  Cmp64RR v41:use v9:use
  trap-if #7 #4
  MovdquRM v42:def [v3+v41*1+0 x0 f0 m0 c-]
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "loads parity on",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov32RM v7:def [v3+v5*1+16 x0 f1 m0 c-]
  Mov64RM v8:def [v3+v5*1+8 x0 f1 m0 c-]
  MovssRM v9:def [v3+v5*1+0 x0 f1 m0 c-]
  MovsdRM v10:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx32M8 v11:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M8 v12:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx32M16 v13:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M16 v14:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx64M8 v15:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M8 v16:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx64M16 v17:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M16 v18:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsxd64M32 v19:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov32RM v20:def [v3+v5*1+0 x0 f1 m0 c-]
  MovdquRM v21:def [v3+v5*1+4096 x0 f1 m0 c-]
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "loads parity off",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov32RM v7:def [v3+v5*1+16 x0 f1 m0 c-]
  Mov64RM v8:def [v3+v5*1+8 x0 f1 m0 c-]
  MovssRM v9:def [v3+v5*1+0 x0 f1 m0 c-]
  MovsdRM v10:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx32M8 v11:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M8 v12:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx32M16 v13:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M16 v14:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx64M8 v15:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M8 v16:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsx64M16 v17:def [v3+v5*1+0 x0 f1 m0 c-]
  Movzx32M16 v18:def [v3+v5*1+0 x0 f1 m0 c-]
  Movsxd64M32 v19:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov32RM v20:def [v3+v5*1+0 x0 f1 m0 c-]
  MovdquRM v21:def [v3+v5*1+4096 x0 f1 m0 c-]
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "loads capped on",
      R"text(B0:
  entry #1 #2 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RR v5:def v0:use
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v5:usedef k0.0
  Mov32RM v6:def [v3+v5*1+0 x0 f1 m0 c-]
  Mov32RR v7:def v0:use
  Cmp64RR v7:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v7:usedef k0.0
  Mov32RM v8:def [v3+v7*1+16 x0 f1 m0 c-]
  Mov32RR v9:def v0:use
  Cmp64RR v9:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v9:usedef k0.0
  Mov64RM v10:def [v3+v9*1+8 x0 f1 m0 c-]
  Mov32RR v11:def v0:use
  Cmp64RR v11:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v11:usedef k0.0
  MovssRM v12:def [v3+v11*1+0 x0 f1 m0 c-]
  Mov32RR v13:def v0:use
  Cmp64RR v13:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v13:usedef k0.0
  MovsdRM v14:def [v3+v13*1+0 x0 f1 m0 c-]
  Mov32RR v15:def v0:use
  Cmp64RR v15:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v15:usedef k0.0
  Movsx32M8 v16:def [v3+v15*1+0 x0 f1 m0 c-]
  Mov32RR v17:def v0:use
  Cmp64RR v17:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v17:usedef k0.0
  Movzx32M8 v18:def [v3+v17*1+0 x0 f1 m0 c-]
  Mov32RR v19:def v0:use
  Cmp64RR v19:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v19:usedef k0.0
  Movsx32M16 v20:def [v3+v19*1+0 x0 f1 m0 c-]
  Mov32RR v21:def v0:use
  Cmp64RR v21:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v21:usedef k0.0
  Movzx32M16 v22:def [v3+v21*1+0 x0 f1 m0 c-]
  Mov32RR v23:def v0:use
  Cmp64RR v23:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v23:usedef k0.0
  Movsx64M8 v24:def [v3+v23*1+0 x0 f1 m0 c-]
  Mov32RR v25:def v0:use
  Cmp64RR v25:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v25:usedef k0.0
  Movzx32M8 v26:def [v3+v25*1+0 x0 f1 m0 c-]
  Mov32RR v27:def v0:use
  Cmp64RR v27:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v27:usedef k0.0
  Movsx64M16 v28:def [v3+v27*1+0 x0 f1 m0 c-]
  Mov32RR v29:def v0:use
  Cmp64RR v29:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v29:usedef k0.0
  Movzx32M16 v30:def [v3+v29*1+0 x0 f1 m0 c-]
  Mov32RR v31:def v0:use
  Cmp64RR v31:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v31:usedef k0.0
  Movsxd64M32 v32:def [v3+v31*1+0 x0 f1 m0 c-]
  Mov32RR v33:def v0:use
  Cmp64RR v33:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v33:usedef k0.0
  Mov32RM v34:def [v3+v33*1+0 x0 f1 m0 c-]
  Mov32RR v35:def v0:use
  Cmp64RR v35:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v35:usedef k0.0
  MovdquRM v36:def [v3+v35*1+4096 x0 f1 m0 c-]
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "loads avx2",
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
  Lea64RM v6:def [v4+-*1+-2 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-8 x0 f0 m0 c-]
  Lea64RM v9:def [v4+-*1+-16 x0 f0 m0 c-]
  Mov32RR v10:def v0:use
  Mov64RR v11:def v10:use
  Cmp64RR v11:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  Mov32RM v12:def [v3+v11*1+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+-*1+16 x0 f0 m0 c-]
  Cmp64RR v13:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov32RM v14:def [v3+v13*1+0 x0 f0 m0 c-]
  Lea64RM v15:def [v10+-*1+8 x0 f0 m0 c-]
  Cmp64RR v15:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Mov64RM v16:def [v3+v15*1+0 x0 f0 m0 c-]
  Mov64RR v17:def v10:use
  Cmp64RR v17:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v17:usedef k0.0
  MovssRM v18:def [v3+v17*1+0 x0 f0 m0 c-]
  Mov64RR v19:def v10:use
  Cmp64RR v19:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  MovsdRM v20:def [v3+v19*1+0 x0 f0 m0 c-]
  Mov64RR v21:def v10:use
  Cmp64RR v21:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v21:usedef k0.0
  Movsx32M8 v22:def [v3+v21*1+0 x0 f0 m0 c-]
  Mov64RR v23:def v10:use
  Cmp64RR v23:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  Movzx32M8 v24:def [v3+v23*1+0 x0 f0 m0 c-]
  Mov64RR v25:def v10:use
  Cmp64RR v25:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v25:usedef k0.0
  Movsx32M16 v26:def [v3+v25*1+0 x0 f0 m0 c-]
  Mov64RR v27:def v10:use
  Cmp64RR v27:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v27:usedef k0.0
  Movzx32M16 v28:def [v3+v27*1+0 x0 f0 m0 c-]
  Mov64RR v29:def v10:use
  Cmp64RR v29:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v29:usedef k0.0
  Movsx64M8 v30:def [v3+v29*1+0 x0 f0 m0 c-]
  Mov64RR v31:def v10:use
  Cmp64RR v31:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v31:usedef k0.0
  Movzx32M8 v32:def [v3+v31*1+0 x0 f0 m0 c-]
  Mov64RR v33:def v10:use
  Cmp64RR v33:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  Movsx64M16 v34:def [v3+v33*1+0 x0 f0 m0 c-]
  Mov64RR v35:def v10:use
  Cmp64RR v35:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v35:usedef k0.0
  Movzx32M16 v36:def [v3+v35*1+0 x0 f0 m0 c-]
  Mov64RR v37:def v10:use
  Cmp64RR v37:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v37:usedef k0.0
  Movsxd64M32 v38:def [v3+v37*1+0 x0 f0 m0 c-]
  Mov64RR v39:def v10:use
  Cmp64RR v39:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v39:usedef k0.0
  Mov32RM v40:def [v3+v39*1+0 x0 f0 m0 c-]
  Lea64RM v41:def [v10+-*1+4096 x0 f0 m0 c-]
  Cmp64RR v41:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v41:usedef k0.0
  VmovdquRM v42:def [v3+v41*1+0 x0 f0 m0 c-]
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "loads64 on",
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
  Lea64RM v6:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-8 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-16 x0 f0 m0 c-]
  Mov64RR v9:def v0:use
  Cmp64RR v9:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov32RM v10:def [v3+v9*1+0 x0 f0 m0 c-]
  Mov64RR v11:def v0:use
  Add64RI v11:usedef #3
  Mov64RI32 v12:def #-1
  Cmovcc64RR #2 v11:usedef v12:use
  Cmp64RR v11:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  Movsx64M8 v13:def [v3+v11*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v0:use
  Cmp64RR v14:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v14:usedef k0.0
  MovsdRM v15:def [v3+v14*1+0 x0 f0 m0 c-]
  Mov64RR v16:def v0:use
  Cmp64RR v16:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  MovdquRM v17:def [v3+v16*1+0 x0 f0 m0 c-]
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "loads64 parity",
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
  Lea64RM v6:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-8 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-16 x0 f0 m0 c-]
  Mov64RR v9:def v0:use
  Cmp64RR v9:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov32RM v10:def [v3+v9*1+0 x0 f0 m0 c-]
  Mov64RR v11:def v0:use
  Add64RI v11:usedef #3
  Mov64RI32 v12:def #-1
  Cmovcc64RR #2 v11:usedef v12:use
  Cmp64RR v11:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  Movsx64M8 v13:def [v3+v11*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v0:use
  Cmp64RR v14:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v14:usedef k0.0
  MovsdRM v15:def [v3+v14*1+0 x0 f0 m0 c-]
  Mov64RR v16:def v0:use
  Cmp64RR v16:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  MovdquRM v17:def [v3+v16*1+0 x0 f0 m0 c-]
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffffffffffff
)text" },
    { "stores on",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Lea64RM v9:def [v8+-*1+-1 x0 f0 m0 c-]
  Lea64RM v10:def [v8+-*1+-2 x0 f0 m0 c-]
  Lea64RM v11:def [v8+-*1+-4 x0 f0 m0 c-]
  Lea64RM v12:def [v8+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v8+-*1+-16 x0 f0 m0 c-]
  Mov32RR v14:def v0:use
  Mov64RR v15:def v14:use
  Cmp64RR v15:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Mov32MR [v7+v15*1+0 x0 f0 m0 c-] v0:use
  Lea64RM v16:def [v14+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  Mov32MR [v7+v16*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v17:def v14:use
  Cmp64RR v17:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v17:usedef k0.0
  Mov64MR [v7+v17*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v18:def v14:use
  Cmp64RR v18:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v18:usedef k0.0
  MovssMR [v7+v18*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v19:def v14:use
  Cmp64RR v19:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  MovsdMR [v7+v19*1+0 x0 f0 m0 c-] v3:use
  Lea64RM v20:def [v14+-*1+32 x0 f0 m0 c-]
  Cmp64RR v20:use v13:use
  trap-if #7 #4
  Cmovcc64RM #7 v20:usedef k0.0
  MovdquMR [v7+v20*1+0 x0 f0 m0 c-] v4:use
  Mov64RR v21:def v14:use
  Cmp64RR v21:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v21:usedef k0.0
  Mov8MR [v7+v21*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v22:def v14:use
  Cmp64RR v22:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v22:usedef k0.0
  Mov16MR [v7+v22*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v23:def v14:use
  Cmp64RR v23:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  Mov8MR [v7+v23*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v24:def v14:use
  Cmp64RR v24:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v24:usedef k0.0
  Mov16MR [v7+v24*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v25:def v14:use
  Cmp64RR v25:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v25:usedef k0.0
  Mov32MR [v7+v25*1+0 x0 f0 m0 c-] v1:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "stores off",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Lea64RM v9:def [v8+-*1+-1 x0 f0 m0 c-]
  Lea64RM v10:def [v8+-*1+-2 x0 f0 m0 c-]
  Lea64RM v11:def [v8+-*1+-4 x0 f0 m0 c-]
  Lea64RM v12:def [v8+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v8+-*1+-16 x0 f0 m0 c-]
  Mov32RR v14:def v0:use
  Mov64RR v15:def v14:use
  Cmp64RR v15:use v11:use
  trap-if #7 #4
  Mov32MR [v7+v15*1+0 x0 f0 m0 c-] v0:use
  Lea64RM v16:def [v14+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v11:use
  trap-if #7 #4
  Mov32MR [v7+v16*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v17:def v14:use
  Cmp64RR v17:use v12:use
  trap-if #7 #4
  Mov64MR [v7+v17*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v18:def v14:use
  Cmp64RR v18:use v11:use
  trap-if #7 #4
  MovssMR [v7+v18*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v19:def v14:use
  Cmp64RR v19:use v12:use
  trap-if #7 #4
  MovsdMR [v7+v19*1+0 x0 f0 m0 c-] v3:use
  Lea64RM v20:def [v14+-*1+32 x0 f0 m0 c-]
  Cmp64RR v20:use v13:use
  trap-if #7 #4
  MovdquMR [v7+v20*1+0 x0 f0 m0 c-] v4:use
  Mov64RR v21:def v14:use
  Cmp64RR v21:use v9:use
  trap-if #7 #4
  Mov8MR [v7+v21*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v22:def v14:use
  Cmp64RR v22:use v10:use
  trap-if #7 #4
  Mov16MR [v7+v22*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v23:def v14:use
  Cmp64RR v23:use v9:use
  trap-if #7 #4
  Mov8MR [v7+v23*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v24:def v14:use
  Cmp64RR v24:use v10:use
  trap-if #7 #4
  Mov16MR [v7+v24*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v25:def v14:use
  Cmp64RR v25:use v11:use
  trap-if #7 #4
  Mov32MR [v7+v25*1+0 x0 f0 m0 c-] v1:use
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "stores parity",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov32RR v9:def v0:use
  Mov32MR [v7+v9*1+0 x0 f1 m0 c-] v0:use
  Mov32MR [v7+v9*1+8 x0 f1 m0 c-] v0:use
  Mov64MR [v7+v9*1+0 x0 f1 m0 c-] v1:use
  MovssMR [v7+v9*1+0 x0 f1 m0 c-] v2:use
  MovsdMR [v7+v9*1+0 x0 f1 m0 c-] v3:use
  MovdquMR [v7+v9*1+32 x0 f1 m0 c-] v4:use
  Mov8MR [v7+v9*1+0 x0 f1 m0 c-] v0:use
  Mov16MR [v7+v9*1+0 x0 f1 m0 c-] v0:use
  Mov8MR [v7+v9*1+0 x0 f1 m0 c-] v1:use
  Mov16MR [v7+v9*1+0 x0 f1 m0 c-] v1:use
  Mov32MR [v7+v9*1+0 x0 f1 m0 c-] v1:use
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "stores capped",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov32RR v9:def v0:use
  Cmp64RR v9:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v9:usedef k0.0
  Mov32MR [v7+v9*1+0 x0 f1 m0 c-] v0:use
  Mov32RR v10:def v0:use
  Cmp64RR v10:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v10:usedef k0.0
  Mov32MR [v7+v10*1+8 x0 f1 m0 c-] v0:use
  Mov32RR v11:def v0:use
  Cmp64RR v11:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v11:usedef k0.0
  Mov64MR [v7+v11*1+0 x0 f1 m0 c-] v1:use
  Mov32RR v12:def v0:use
  Cmp64RR v12:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v12:usedef k0.0
  MovssMR [v7+v12*1+0 x0 f1 m0 c-] v2:use
  Mov32RR v13:def v0:use
  Cmp64RR v13:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v13:usedef k0.0
  MovsdMR [v7+v13*1+0 x0 f1 m0 c-] v3:use
  Mov32RR v14:def v0:use
  Cmp64RR v14:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v14:usedef k0.0
  MovdquMR [v7+v14*1+32 x0 f1 m0 c-] v4:use
  Mov32RR v15:def v0:use
  Cmp64RR v15:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v15:usedef k0.0
  Mov8MR [v7+v15*1+0 x0 f1 m0 c-] v0:use
  Mov32RR v16:def v0:use
  Cmp64RR v16:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v16:usedef k0.0
  Mov16MR [v7+v16*1+0 x0 f1 m0 c-] v0:use
  Mov32RR v17:def v0:use
  Cmp64RR v17:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v17:usedef k0.0
  Mov8MR [v7+v17*1+0 x0 f1 m0 c-] v1:use
  Mov32RR v18:def v0:use
  Cmp64RR v18:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v18:usedef k0.0
  Mov16MR [v7+v18*1+0 x0 f1 m0 c-] v1:use
  Mov32RR v19:def v0:use
  Cmp64RR v19:use v8:use
  trap-if #3 #4
  Cmovcc64RM #3 v19:usedef k0.0
  Mov32MR [v7+v19*1+0 x0 f1 m0 c-] v1:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "stores avx2",
      R"text(B0:
  entry #1 #2 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Lea64RM v9:def [v8+-*1+-1 x0 f0 m0 c-]
  Lea64RM v10:def [v8+-*1+-2 x0 f0 m0 c-]
  Lea64RM v11:def [v8+-*1+-4 x0 f0 m0 c-]
  Lea64RM v12:def [v8+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v8+-*1+-16 x0 f0 m0 c-]
  Mov32RR v14:def v0:use
  Mov64RR v15:def v14:use
  Cmp64RR v15:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Mov32MR [v7+v15*1+0 x0 f0 m0 c-] v0:use
  Lea64RM v16:def [v14+-*1+8 x0 f0 m0 c-]
  Cmp64RR v16:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  Mov32MR [v7+v16*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v17:def v14:use
  Cmp64RR v17:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v17:usedef k0.0
  Mov64MR [v7+v17*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v18:def v14:use
  Cmp64RR v18:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v18:usedef k0.0
  MovssMR [v7+v18*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v19:def v14:use
  Cmp64RR v19:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  MovsdMR [v7+v19*1+0 x0 f0 m0 c-] v3:use
  Lea64RM v20:def [v14+-*1+32 x0 f0 m0 c-]
  Cmp64RR v20:use v13:use
  trap-if #7 #4
  Cmovcc64RM #7 v20:usedef k0.0
  MovdquMR [v7+v20*1+0 x0 f0 m0 c-] v4:use
  Mov64RR v21:def v14:use
  Cmp64RR v21:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v21:usedef k0.0
  Mov8MR [v7+v21*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v22:def v14:use
  Cmp64RR v22:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v22:usedef k0.0
  Mov16MR [v7+v22*1+0 x0 f0 m0 c-] v0:use
  Mov64RR v23:def v14:use
  Cmp64RR v23:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  Mov8MR [v7+v23*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v24:def v14:use
  Cmp64RR v24:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v24:usedef k0.0
  Mov16MR [v7+v24*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v25:def v14:use
  Cmp64RR v25:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v25:usedef k0.0
  Mov32MR [v7+v25*1+0 x0 f0 m0 c-] v1:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "store immediates on",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-1 x0 f0 m0 c-]
  Lea64RM v6:def [v4+-*1+-2 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-8 x0 f0 m0 c-]
  Mov32RR v9:def v0:use
  Mov64RR v10:def v9:use
  Cmp64RR v10:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v10:usedef k0.0
  Mov32MI [v3+v10*1+0 x0 f0 m0 c-] #7
  Lea64RM v11:def [v9+-*1+4 x0 f0 m0 c-]
  Cmp64RR v11:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  Mov32MI [v3+v11*1+0 x0 f0 m0 c-] #-1
  Mov64RR v12:def v9:use
  Cmp64RR v12:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v12:usedef k0.0
  Mov64MI32 [v3+v12*1+0 x0 f0 m0 c-] #5
  Mov64RR v13:def v9:use
  Cmp64RR v13:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov64MI32 [v3+v13*1+0 x0 f0 m0 c-] #-9
  Mov64RI v14:def #4294967296
  Mov64RR v15:def v9:use
  Cmp64RR v15:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Mov64MR [v3+v15*1+0 x0 f0 m0 c-] v14:use
  Mov64RR v16:def v9:use
  Cmp64RR v16:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  Mov8MI [v3+v16*1+0 x0 f0 m0 c-] #44
  Mov32RI v17:def #70000
  Mov64RR v18:def v9:use
  Cmp64RR v18:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v18:usedef k0.0
  Mov16MR [v3+v18*1+0 x0 f0 m0 c-] v17:use
  Mov64RR v19:def v9:use
  Cmp64RR v19:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  Mov8MI [v3+v19*1+0 x0 f0 m0 c-] #255
  Mov64RR v20:def v9:use
  Cmp64RR v20:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v20:usedef k0.0
  Mov32MI [v3+v20*1+0 x0 f0 m0 c-] #591751049
  MovssRM v21:def k0.1
  Mov64RR v22:def v9:use
  Cmp64RR v22:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v22:usedef k0.0
  MovssMR [v3+v22*1+0 x0 f0 m0 c-] v21:use
  MovsdRM v23:def k0.2
  Mov64RR v24:def v9:use
  Cmp64RR v24:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v24:usedef k0.0
  MovsdMR [v3+v24*1+0 x0 f0 m0 c-] v23:use
  return #0 #0 #0 #0 #0
constants: 0x0 0x3fc00000 0xc004000000000000
register constants: 0x100000000 0x11170
)text" },
    { "store immediates parity",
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
  Mov32MI [v3+v5*1+0 x0 f1 m0 c-] #7
  Mov32MI [v3+v5*1+4 x0 f1 m0 c-] #-1
  Mov64MI32 [v3+v5*1+0 x0 f1 m0 c-] #5
  Mov64MI32 [v3+v5*1+0 x0 f1 m0 c-] #-9
  Mov64RI v6:def #4294967296
  Mov64MR [v3+v5*1+0 x0 f1 m0 c-] v6:use
  Mov8MI [v3+v5*1+0 x0 f1 m0 c-] #44
  Mov32RI v7:def #70000
  Mov16MR [v3+v5*1+0 x0 f1 m0 c-] v7:use
  Mov8MI [v3+v5*1+0 x0 f1 m0 c-] #255
  Mov32MI [v3+v5*1+0 x0 f1 m0 c-] #591751049
  MovssRM v8:def k0.0
  MovssMR [v3+v5*1+0 x0 f1 m0 c-] v8:use
  MovsdRM v9:def k0.1
  MovsdMR [v3+v5*1+0 x0 f1 m0 c-] v9:use
  return #0 #0 #0 #0 #0
constants: 0x3fc00000 0xc004000000000000
register constants: 0x100000000 0x11170
)text" },
    { "second memory on",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v10:def [v9+-*1+8 x0 f0 m0 c-]
  Lea64RM v11:def [v10+-*1+-4 x0 f0 m0 c-]
  Mov32RR v12:def v0:use
  Mov64RR v13:def v12:use
  Cmp64RR v13:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov32MR [v7+v13*1+0 x0 f0 m1 c-] v0:use
  Lea64RM v14:def [v12+-*1+4 x0 f0 m0 c-]
  Cmp64RR v14:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v14:usedef k0.0
  Mov32RM v15:def [v7+v14*1+0 x0 f0 m1 c-]
  Mov64RR v16:def v10:use
  Shr64RI8 v16:usedef #16
  Mov32RR v17:def v16:use
  Lea32RM v18:def [v15+v17*1+0 x0 f0 m0 c-]
  return v18:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "second memory bound",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v10:def [v9+-*1+8 x0 f0 m0 c-]
  Lea64RM v11:def [v10+-*1+-4 x0 f0 m0 c-]
  Mov32RR v12:def v0:use
  Mov64RR v13:def v12:use
  Cmp64RR v13:use v11:use
  trap-if #7 #4
  Mov32MR [v7+v13*1+0 x0 f0 m1 c-] v0:use
  Lea64RM v14:def [v12+-*1+4 x0 f0 m0 c-]
  Cmp64RR v14:use v11:use
  trap-if #7 #4
  Mov32RM v15:def [v7+v14*1+0 x0 f0 m1 c-]
  Mov64RR v16:def v10:use
  Shr64RI8 v16:usedef #16
  Mov32RR v17:def v16:use
  Lea32RM v18:def [v15+v17*1+0 x0 f0 m0 c-]
  return v18:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "second memory parity",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v10:def [v9+-*1+8 x0 f0 m0 c-]
  Mov32RR v11:def v0:use
  Mov32MR [v7+v11*1+0 x0 f1 m1 c-] v0:use
  Mov32RM v12:def [v7+v11*1+4 x0 f1 m1 c-]
  Mov64RR v13:def v10:use
  Shr64RI8 v13:usedef #16
  Mov32RR v14:def v13:use
  Lea32RM v15:def [v12+v14*1+0 x0 f0 m0 c-]
  return v15:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "shared memory size",
      R"text(B0:
  entry #1 #1 #3
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v1:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v2:def [v1+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v1+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RR v7:def v6:use
  Shr64RI8 v7:usedef #16
  Mov32RR v8:def v7:use
  Mov64RM v9:def [p0.14+-*1+8 x0 f0 m0 c-]
  Mov64RM v10:def [v9+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Mov64RR v12:def v11:use
  Shr64RI8 v12:usedef #16
  Mov32RR v13:def v12:use
  Lea32RM v14:def [v8+v13*1+0 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #3
  return v14:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "atomic accesses",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v10:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v11+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v13:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov64RM v14:def [v4+v13*1+0 x0 f0 m0 c-]
  Mov64RM v15:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Lea64RM v17:def [v16+-*1+-1 x0 f0 m0 c-]
  Mov64RR v18:def v7:use
  Cmp64RR v18:use v17:use
  trap-if #7 #4
  Cmovcc64RM #7 v18:usedef k0.0
  Movzx32M8 v19:def [v4+v18*1+0 x0 f0 m0 c-]
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v20:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v21:def [v20+-*1+8 x0 f0 m0 c-]
  Lea64RM v22:def [v21+-*1+-2 x0 f0 m0 c-]
  Mov64RR v23:def v7:use
  Cmp64RR v23:use v22:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  Movzx32M16 v24:def [v4+v23*1+0 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v25:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+8 x0 f0 m0 c-]
  Lea64RM v27:def [v26+-*1+-4 x0 f0 m0 c-]
  Mov64RR v28:def v7:use
  Cmp64RR v28:use v27:use
  trap-if #7 #4
  Cmovcc64RM #7 v28:usedef k0.0
  Mov32RM v29:def [v4+v28*1+0 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-4 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  Mov32RR v34:def v0:use
  Xchg32MR [v4+v33*1+0 x0 f0 m0 c-] v34:usedef
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v35:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Lea64RM v37:def [v36+-*1+-8 x0 f0 m0 c-]
  Lea64RM v38:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v38:use v37:use
  trap-if #7 #4
  Cmovcc64RM #7 v38:usedef k0.0
  Mov64RR v39:def v1:use
  Xchg64MR [v4+v38*1+0 x0 f0 m0 c-] v39:usedef
  Mov64RM v40:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [v40+-*1+8 x0 f0 m0 c-]
  Lea64RM v42:def [v41+-*1+-1 x0 f0 m0 c-]
  Mov64RR v43:def v7:use
  Cmp64RR v43:use v42:use
  trap-if #7 #4
  Cmovcc64RM #7 v43:usedef k0.0
  Mov32RR v44:def v0:use
  Xchg8MR [v4+v43*1+0 x0 f0 m0 c-] v44:usedef
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v45:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v46:def [v45+-*1+8 x0 f0 m0 c-]
  Lea64RM v47:def [v46+-*1+-2 x0 f0 m0 c-]
  Mov64RR v48:def v7:use
  Cmp64RR v48:use v47:use
  trap-if #7 #4
  Cmovcc64RM #7 v48:usedef k0.0
  Mov32RR v49:def v0:use
  Xchg16MR [v4+v48*1+0 x0 f0 m0 c-] v49:usedef
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v50:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Lea64RM v52:def [v51+-*1+-4 x0 f0 m0 c-]
  Mov64RR v53:def v7:use
  Cmp64RR v53:use v52:use
  trap-if #7 #4
  Cmovcc64RM #7 v53:usedef k0.0
  Mov32RR v54:def v1:use
  Xchg32MR [v4+v53*1+0 x0 f0 m0 c-] v54:usedef
  Mfence
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic accesses off",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v10:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v11+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v13:use v12:use
  trap-if #7 #4
  Mov64RM v14:def [v4+v13*1+0 x0 f0 m0 c-]
  Mov64RM v15:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Lea64RM v17:def [v16+-*1+-1 x0 f0 m0 c-]
  Mov64RR v18:def v7:use
  Cmp64RR v18:use v17:use
  trap-if #7 #4
  Movzx32M8 v19:def [v4+v18*1+0 x0 f0 m0 c-]
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v20:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v21:def [v20+-*1+8 x0 f0 m0 c-]
  Lea64RM v22:def [v21+-*1+-2 x0 f0 m0 c-]
  Mov64RR v23:def v7:use
  Cmp64RR v23:use v22:use
  trap-if #7 #4
  Movzx32M16 v24:def [v4+v23*1+0 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v25:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+8 x0 f0 m0 c-]
  Lea64RM v27:def [v26+-*1+-4 x0 f0 m0 c-]
  Mov64RR v28:def v7:use
  Cmp64RR v28:use v27:use
  trap-if #7 #4
  Mov32RM v29:def [v4+v28*1+0 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-4 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Mov32RR v34:def v0:use
  Xchg32MR [v4+v33*1+0 x0 f0 m0 c-] v34:usedef
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v35:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Lea64RM v37:def [v36+-*1+-8 x0 f0 m0 c-]
  Lea64RM v38:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v38:use v37:use
  trap-if #7 #4
  Mov64RR v39:def v1:use
  Xchg64MR [v4+v38*1+0 x0 f0 m0 c-] v39:usedef
  Mov64RM v40:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [v40+-*1+8 x0 f0 m0 c-]
  Lea64RM v42:def [v41+-*1+-1 x0 f0 m0 c-]
  Mov64RR v43:def v7:use
  Cmp64RR v43:use v42:use
  trap-if #7 #4
  Mov32RR v44:def v0:use
  Xchg8MR [v4+v43*1+0 x0 f0 m0 c-] v44:usedef
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v45:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v46:def [v45+-*1+8 x0 f0 m0 c-]
  Lea64RM v47:def [v46+-*1+-2 x0 f0 m0 c-]
  Mov64RR v48:def v7:use
  Cmp64RR v48:use v47:use
  trap-if #7 #4
  Mov32RR v49:def v0:use
  Xchg16MR [v4+v48*1+0 x0 f0 m0 c-] v49:usedef
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v50:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Lea64RM v52:def [v51+-*1+-4 x0 f0 m0 c-]
  Mov64RR v53:def v7:use
  Cmp64RR v53:use v52:use
  trap-if #7 #4
  Mov32RR v54:def v1:use
  Xchg32MR [v4+v53*1+0 x0 f0 m0 c-] v54:usedef
  Mfence
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "atomic fence",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v10:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v11+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v13:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov64RM v14:def [v4+v13*1+0 x0 f0 m0 c-]
  Mov64RM v15:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Lea64RM v17:def [v16+-*1+-1 x0 f0 m0 c-]
  Mov64RR v18:def v7:use
  Cmp64RR v18:use v17:use
  trap-if #7 #4
  Cmovcc64RM #7 v18:usedef k0.0
  Movzx32M8 v19:def [v4+v18*1+0 x0 f0 m0 c-]
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v20:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v21:def [v20+-*1+8 x0 f0 m0 c-]
  Lea64RM v22:def [v21+-*1+-2 x0 f0 m0 c-]
  Mov64RR v23:def v7:use
  Cmp64RR v23:use v22:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  Movzx32M16 v24:def [v4+v23*1+0 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v25:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+8 x0 f0 m0 c-]
  Lea64RM v27:def [v26+-*1+-4 x0 f0 m0 c-]
  Mov64RR v28:def v7:use
  Cmp64RR v28:use v27:use
  trap-if #7 #4
  Cmovcc64RM #7 v28:usedef k0.0
  Mov32RM v29:def [v4+v28*1+0 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-4 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  Mov32RR v34:def v0:use
  Xchg32MR [v4+v33*1+0 x0 f0 m0 c-] v34:usedef
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v35:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Lea64RM v37:def [v36+-*1+-8 x0 f0 m0 c-]
  Lea64RM v38:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v38:use v37:use
  trap-if #7 #4
  Cmovcc64RM #7 v38:usedef k0.0
  Mov64RR v39:def v1:use
  Xchg64MR [v4+v38*1+0 x0 f0 m0 c-] v39:usedef
  Mov64RM v40:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [v40+-*1+8 x0 f0 m0 c-]
  Lea64RM v42:def [v41+-*1+-1 x0 f0 m0 c-]
  Mov64RR v43:def v7:use
  Cmp64RR v43:use v42:use
  trap-if #7 #4
  Cmovcc64RM #7 v43:usedef k0.0
  Mov32RR v44:def v0:use
  Xchg8MR [v4+v43*1+0 x0 f0 m0 c-] v44:usedef
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v45:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v46:def [v45+-*1+8 x0 f0 m0 c-]
  Lea64RM v47:def [v46+-*1+-2 x0 f0 m0 c-]
  Mov64RR v48:def v7:use
  Cmp64RR v48:use v47:use
  trap-if #7 #4
  Cmovcc64RM #7 v48:usedef k0.0
  Mov32RR v49:def v0:use
  Xchg16MR [v4+v48*1+0 x0 f0 m0 c-] v49:usedef
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v50:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Lea64RM v52:def [v51+-*1+-4 x0 f0 m0 c-]
  Mov64RR v53:def v7:use
  Cmp64RR v53:use v52:use
  trap-if #7 #4
  Cmovcc64RM #7 v53:usedef k0.0
  Mov32RR v54:def v1:use
  Xchg32MR [v4+v53*1+0 x0 f0 m0 c-] v54:usedef
  Mfence
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic rmw 32",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RR v9:def v1:use
  Xadd32MR [v4+v8*1+0 x0 f0 m0 c-] v9:usedef
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v10:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v11+-*1+-4 x0 f0 m0 c-]
  Mov64RR v13:def v7:use
  Cmp64RR v13:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov32RR v14:def v1:use
  Neg32R v14:usedef
  Xadd32MR [v4+v13*1+0 x0 f0 m0 c-] v14:usedef
  Mov64RR v15:def v9:use
  Xor32RR v15:usedef v14:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v16:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v17+-*1+-4 x0 f0 m0 c-]
  Mov64RR v19:def v7:use
  Cmp64RR v19:use v18:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  Mov32RM v20:def [v4+v19*1+0 x0 f0 m0 c-]
  atomic-loop #4 #4 [v4+v19*1+0 x0 f0 m0 c-] v1:use v20:usedef v21:early
  Mov64RR v22:def v15:use
  Xor32RR v22:usedef v20:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v23:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+8 x0 f0 m0 c-]
  Lea64RM v25:def [v24+-*1+-4 x0 f0 m0 c-]
  Mov64RR v26:def v7:use
  Cmp64RR v26:use v25:use
  trap-if #7 #4
  Cmovcc64RM #7 v26:usedef k0.0
  Mov32RM v27:def [v4+v26*1+0 x0 f0 m0 c-]
  atomic-loop #5 #4 [v4+v26*1+0 x0 f0 m0 c-] v1:use v27:usedef v28:early
  Mov64RR v29:def v22:use
  Xor32RR v29:usedef v27:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-4 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  Mov32RM v34:def [v4+v33*1+0 x0 f0 m0 c-]
  atomic-loop #6 #4 [v4+v33*1+0 x0 f0 m0 c-] v1:use v34:usedef v35:early
  Mov64RR v36:def v29:use
  Xor32RR v36:usedef v34:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v37:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+8 x0 f0 m0 c-]
  Lea64RM v39:def [v38+-*1+-4 x0 f0 m0 c-]
  Mov64RR v40:def v7:use
  Cmp64RR v40:use v39:use
  trap-if #7 #4
  Cmovcc64RM #7 v40:usedef k0.0
  Mov32RR v41:def v1:use
  Xchg32MR [v4+v40*1+0 x0 f0 m0 c-] v41:usedef
  Mov64RR v42:def v36:use
  Xor32RR v42:usedef v41:use
  Mov64RM v43:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v44:def [v43+-*1+8 x0 f0 m0 c-]
  Lea64RM v45:def [v44+-*1+-1 x0 f0 m0 c-]
  Mov64RR v46:def v7:use
  Cmp64RR v46:use v45:use
  trap-if #7 #4
  Cmovcc64RM #7 v46:usedef k0.0
  Mov32RR v47:def v1:use
  Xadd8MR [v4+v46*1+0 x0 f0 m0 c-] v47:usedef
  Movzx32R8 v48:def v47:use
  Mov64RR v49:def v42:use
  Xor32RR v49:usedef v48:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v50:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Lea64RM v52:def [v51+-*1+-2 x0 f0 m0 c-]
  Mov64RR v53:def v7:use
  Cmp64RR v53:use v52:use
  trap-if #7 #4
  Cmovcc64RM #7 v53:usedef k0.0
  Mov32RR v54:def v1:use
  Neg32R v54:usedef
  Xadd16MR [v4+v53*1+0 x0 f0 m0 c-] v54:usedef
  Movzx32R16 v55:def v54:use
  Mov64RR v56:def v49:use
  Xor32RR v56:usedef v55:use
  Mov64RM v57:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v58:def [v57+-*1+8 x0 f0 m0 c-]
  Lea64RM v59:def [v58+-*1+-1 x0 f0 m0 c-]
  Mov64RR v60:def v7:use
  Cmp64RR v60:use v59:use
  trap-if #7 #4
  Cmovcc64RM #7 v60:usedef k0.0
  Movzx32M8 v61:def [v4+v60*1+0 x0 f0 m0 c-]
  atomic-loop #4 #1 [v4+v60*1+0 x0 f0 m0 c-] v1:use v61:usedef v62:early
  Mov64RR v63:def v56:use
  Xor32RR v63:usedef v61:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v64:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v65:def [v64+-*1+8 x0 f0 m0 c-]
  Lea64RM v66:def [v65+-*1+-2 x0 f0 m0 c-]
  Mov64RR v67:def v7:use
  Cmp64RR v67:use v66:use
  trap-if #7 #4
  Cmovcc64RM #7 v67:usedef k0.0
  Movzx32M16 v68:def [v4+v67*1+0 x0 f0 m0 c-]
  atomic-loop #5 #2 [v4+v67*1+0 x0 f0 m0 c-] v1:use v68:usedef v69:early
  Mov64RR v70:def v63:use
  Xor32RR v70:usedef v68:use
  Mov64RM v71:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v72:def [v71+-*1+8 x0 f0 m0 c-]
  Lea64RM v73:def [v72+-*1+-1 x0 f0 m0 c-]
  Mov64RR v74:def v7:use
  Cmp64RR v74:use v73:use
  trap-if #7 #4
  Cmovcc64RM #7 v74:usedef k0.0
  Movzx32M8 v75:def [v4+v74*1+0 x0 f0 m0 c-]
  atomic-loop #6 #1 [v4+v74*1+0 x0 f0 m0 c-] v1:use v75:usedef v76:early
  Mov64RR v77:def v70:use
  Xor32RR v77:usedef v75:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v78:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v79:def [v78+-*1+8 x0 f0 m0 c-]
  Lea64RM v80:def [v79+-*1+-2 x0 f0 m0 c-]
  Mov64RR v81:def v7:use
  Cmp64RR v81:use v80:use
  trap-if #7 #4
  Cmovcc64RM #7 v81:usedef k0.0
  Mov32RR v82:def v1:use
  Xchg16MR [v4+v81*1+0 x0 f0 m0 c-] v82:usedef
  Movzx32R16 v83:def v82:use
  Mov64RR v84:def v77:use
  Xor32RR v84:usedef v83:use
  Mov64RM v85:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v86:def [v85+-*1+8 x0 f0 m0 c-]
  Lea64RM v87:def [v86+-*1+-1 x0 f0 m0 c-]
  Mov64RR v88:def v7:use
  Cmp64RR v88:use v87:use
  trap-if #7 #4
  Cmovcc64RM #7 v88:usedef k0.0
  Mov32RR v89:def v1:use
  Xchg8MR [v4+v88*1+0 x0 f0 m0 c-] v89:usedef
  Movzx32R8 v90:def v89:use
  Mov64RR v91:def v84:use
  Xor32RR v91:usedef v90:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v91:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic rmw 64",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Test32RI v0:use #7
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov64RR v9:def v1:use
  Xadd64MR [v4+v8*1+0 x0 f0 m0 c-] v9:usedef
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v10:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v11+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v13:use v12:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Mov64RR v14:def v1:use
  Neg64R v14:usedef
  Xadd64MR [v4+v13*1+0 x0 f0 m0 c-] v14:usedef
  Mov64RR v15:def v9:use
  Xor64RR v15:usedef v14:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v16:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v17+-*1+-8 x0 f0 m0 c-]
  Mov64RR v19:def v7:use
  Cmp64RR v19:use v18:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  Mov64RM v20:def [v4+v19*1+0 x0 f0 m0 c-]
  atomic-loop #4 #8 [v4+v19*1+0 x0 f0 m0 c-] v1:use v20:usedef v21:early
  Mov64RR v22:def v15:use
  Xor64RR v22:usedef v20:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v23:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+8 x0 f0 m0 c-]
  Lea64RM v25:def [v24+-*1+-8 x0 f0 m0 c-]
  Mov64RR v26:def v7:use
  Cmp64RR v26:use v25:use
  trap-if #7 #4
  Cmovcc64RM #7 v26:usedef k0.0
  Mov64RM v27:def [v4+v26*1+0 x0 f0 m0 c-]
  atomic-loop #5 #8 [v4+v26*1+0 x0 f0 m0 c-] v1:use v27:usedef v28:early
  Mov64RR v29:def v22:use
  Xor64RR v29:usedef v27:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-8 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  Mov64RM v34:def [v4+v33*1+0 x0 f0 m0 c-]
  atomic-loop #6 #8 [v4+v33*1+0 x0 f0 m0 c-] v1:use v34:usedef v35:early
  Mov64RR v36:def v29:use
  Xor64RR v36:usedef v34:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v37:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+8 x0 f0 m0 c-]
  Lea64RM v39:def [v38+-*1+-8 x0 f0 m0 c-]
  Mov64RR v40:def v7:use
  Cmp64RR v40:use v39:use
  trap-if #7 #4
  Cmovcc64RM #7 v40:usedef k0.0
  Mov64RR v41:def v1:use
  Xchg64MR [v4+v40*1+0 x0 f0 m0 c-] v41:usedef
  Mov64RR v42:def v36:use
  Xor64RR v42:usedef v41:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v43:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v44:def [v43+-*1+8 x0 f0 m0 c-]
  Lea64RM v45:def [v44+-*1+-4 x0 f0 m0 c-]
  Mov64RR v46:def v7:use
  Cmp64RR v46:use v45:use
  trap-if #7 #4
  Cmovcc64RM #7 v46:usedef k0.0
  Mov32RR v47:def v1:use
  Xadd32MR [v4+v46*1+0 x0 f0 m0 c-] v47:usedef
  Mov64RR v48:def v42:use
  Xor64RR v48:usedef v47:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v49:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v50:def [v49+-*1+8 x0 f0 m0 c-]
  Lea64RM v51:def [v50+-*1+-4 x0 f0 m0 c-]
  Mov64RR v52:def v7:use
  Cmp64RR v52:use v51:use
  trap-if #7 #4
  Cmovcc64RM #7 v52:usedef k0.0
  Mov32RR v53:def v1:use
  Neg32R v53:usedef
  Xadd32MR [v4+v52*1+0 x0 f0 m0 c-] v53:usedef
  Mov64RR v54:def v48:use
  Xor64RR v54:usedef v53:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v55:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v56:def [v55+-*1+8 x0 f0 m0 c-]
  Lea64RM v57:def [v56+-*1+-4 x0 f0 m0 c-]
  Mov64RR v58:def v7:use
  Cmp64RR v58:use v57:use
  trap-if #7 #4
  Cmovcc64RM #7 v58:usedef k0.0
  Mov32RM v59:def [v4+v58*1+0 x0 f0 m0 c-]
  atomic-loop #4 #4 [v4+v58*1+0 x0 f0 m0 c-] v1:use v59:usedef v60:early
  Mov64RR v61:def v54:use
  Xor64RR v61:usedef v59:use
  Mov64RM v62:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v63:def [v62+-*1+8 x0 f0 m0 c-]
  Lea64RM v64:def [v63+-*1+-1 x0 f0 m0 c-]
  Mov64RR v65:def v7:use
  Cmp64RR v65:use v64:use
  trap-if #7 #4
  Cmovcc64RM #7 v65:usedef k0.0
  Movzx32M8 v66:def [v4+v65*1+0 x0 f0 m0 c-]
  atomic-loop #5 #1 [v4+v65*1+0 x0 f0 m0 c-] v1:use v66:usedef v67:early
  Mov64RR v68:def v61:use
  Xor64RR v68:usedef v66:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v69:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Lea64RM v71:def [v70+-*1+-2 x0 f0 m0 c-]
  Mov64RR v72:def v7:use
  Cmp64RR v72:use v71:use
  trap-if #7 #4
  Cmovcc64RM #7 v72:usedef k0.0
  Movzx32M16 v73:def [v4+v72*1+0 x0 f0 m0 c-]
  atomic-loop #6 #2 [v4+v72*1+0 x0 f0 m0 c-] v1:use v73:usedef v74:early
  Mov64RR v75:def v68:use
  Xor64RR v75:usedef v73:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v76:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v77:def [v76+-*1+8 x0 f0 m0 c-]
  Lea64RM v78:def [v77+-*1+-4 x0 f0 m0 c-]
  Mov64RR v79:def v7:use
  Cmp64RR v79:use v78:use
  trap-if #7 #4
  Cmovcc64RM #7 v79:usedef k0.0
  Mov32RR v80:def v1:use
  Xchg32MR [v4+v79*1+0 x0 f0 m0 c-] v80:usedef
  Mov64RR v81:def v75:use
  Xor64RR v81:usedef v80:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v81:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic rmw 64 off",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-8 x0 f0 m0 c-]
  Test32RI v0:use #7
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Mov64RR v9:def v1:use
  Xadd64MR [v4+v8*1+0 x0 f0 m0 c-] v9:usedef
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v10:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v11+-*1+-8 x0 f0 m0 c-]
  Lea64RM v13:def [v7+-*1+8 x0 f0 m0 c-]
  Cmp64RR v13:use v12:use
  trap-if #7 #4
  Mov64RR v14:def v1:use
  Neg64R v14:usedef
  Xadd64MR [v4+v13*1+0 x0 f0 m0 c-] v14:usedef
  Mov64RR v15:def v9:use
  Xor64RR v15:usedef v14:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v16:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v17+-*1+-8 x0 f0 m0 c-]
  Mov64RR v19:def v7:use
  Cmp64RR v19:use v18:use
  trap-if #7 #4
  Mov64RM v20:def [v4+v19*1+0 x0 f0 m0 c-]
  atomic-loop #4 #8 [v4+v19*1+0 x0 f0 m0 c-] v1:use v20:usedef v21:early
  Mov64RR v22:def v15:use
  Xor64RR v22:usedef v20:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v23:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+8 x0 f0 m0 c-]
  Lea64RM v25:def [v24+-*1+-8 x0 f0 m0 c-]
  Mov64RR v26:def v7:use
  Cmp64RR v26:use v25:use
  trap-if #7 #4
  Mov64RM v27:def [v4+v26*1+0 x0 f0 m0 c-]
  atomic-loop #5 #8 [v4+v26*1+0 x0 f0 m0 c-] v1:use v27:usedef v28:early
  Mov64RR v29:def v22:use
  Xor64RR v29:usedef v27:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-8 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Mov64RM v34:def [v4+v33*1+0 x0 f0 m0 c-]
  atomic-loop #6 #8 [v4+v33*1+0 x0 f0 m0 c-] v1:use v34:usedef v35:early
  Mov64RR v36:def v29:use
  Xor64RR v36:usedef v34:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v37:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+8 x0 f0 m0 c-]
  Lea64RM v39:def [v38+-*1+-8 x0 f0 m0 c-]
  Mov64RR v40:def v7:use
  Cmp64RR v40:use v39:use
  trap-if #7 #4
  Mov64RR v41:def v1:use
  Xchg64MR [v4+v40*1+0 x0 f0 m0 c-] v41:usedef
  Mov64RR v42:def v36:use
  Xor64RR v42:usedef v41:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v43:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v44:def [v43+-*1+8 x0 f0 m0 c-]
  Lea64RM v45:def [v44+-*1+-4 x0 f0 m0 c-]
  Mov64RR v46:def v7:use
  Cmp64RR v46:use v45:use
  trap-if #7 #4
  Mov32RR v47:def v1:use
  Xadd32MR [v4+v46*1+0 x0 f0 m0 c-] v47:usedef
  Mov64RR v48:def v42:use
  Xor64RR v48:usedef v47:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v49:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v50:def [v49+-*1+8 x0 f0 m0 c-]
  Lea64RM v51:def [v50+-*1+-4 x0 f0 m0 c-]
  Mov64RR v52:def v7:use
  Cmp64RR v52:use v51:use
  trap-if #7 #4
  Mov32RR v53:def v1:use
  Neg32R v53:usedef
  Xadd32MR [v4+v52*1+0 x0 f0 m0 c-] v53:usedef
  Mov64RR v54:def v48:use
  Xor64RR v54:usedef v53:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v55:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v56:def [v55+-*1+8 x0 f0 m0 c-]
  Lea64RM v57:def [v56+-*1+-4 x0 f0 m0 c-]
  Mov64RR v58:def v7:use
  Cmp64RR v58:use v57:use
  trap-if #7 #4
  Mov32RM v59:def [v4+v58*1+0 x0 f0 m0 c-]
  atomic-loop #4 #4 [v4+v58*1+0 x0 f0 m0 c-] v1:use v59:usedef v60:early
  Mov64RR v61:def v54:use
  Xor64RR v61:usedef v59:use
  Mov64RM v62:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v63:def [v62+-*1+8 x0 f0 m0 c-]
  Lea64RM v64:def [v63+-*1+-1 x0 f0 m0 c-]
  Mov64RR v65:def v7:use
  Cmp64RR v65:use v64:use
  trap-if #7 #4
  Movzx32M8 v66:def [v4+v65*1+0 x0 f0 m0 c-]
  atomic-loop #5 #1 [v4+v65*1+0 x0 f0 m0 c-] v1:use v66:usedef v67:early
  Mov64RR v68:def v61:use
  Xor64RR v68:usedef v66:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v69:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Lea64RM v71:def [v70+-*1+-2 x0 f0 m0 c-]
  Mov64RR v72:def v7:use
  Cmp64RR v72:use v71:use
  trap-if #7 #4
  Movzx32M16 v73:def [v4+v72*1+0 x0 f0 m0 c-]
  atomic-loop #6 #2 [v4+v72*1+0 x0 f0 m0 c-] v1:use v73:usedef v74:early
  Mov64RR v75:def v68:use
  Xor64RR v75:usedef v73:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v76:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v77:def [v76+-*1+8 x0 f0 m0 c-]
  Lea64RM v78:def [v77+-*1+-4 x0 f0 m0 c-]
  Mov64RR v79:def v7:use
  Cmp64RR v79:use v78:use
  trap-if #7 #4
  Mov32RR v80:def v1:use
  Xchg32MR [v4+v79*1+0 x0 f0 m0 c-] v80:usedef
  Mov64RR v81:def v75:use
  Xor64RR v81:usedef v80:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v81:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "atomic cmpxchg",
      R"text(B0:
  entry #1 #1 #7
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
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v8:def v0:use
  Mov64RR v9:def v8:use
  Cmp64RR v9:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov32RR p0.0:def v0:use
  Cmpxchg32MR [v4+v9*1+0 x0 f0 m0 c-] v7:use p0.0:usedef
  Mov64RR v10:def p0.0:use
  Mov32RR v11:def v10:use
  Mov64RM v12:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v13:def [v12+-*1+8 x0 f0 m0 c-]
  Lea64RM v14:def [v13+-*1+-1 x0 f0 m0 c-]
  Mov64RR v15:def v8:use
  Cmp64RR v15:use v14:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Movzx32R8 p0.0:def v0:use
  Cmpxchg8MR [v4+v15*1+0 x0 f0 m0 c-] v0:use p0.0:usedef
  Mov64RR v16:def p0.0:use
  Mov32RR v17:def v16:use
  Mov64RR v18:def v11:use
  Xor64RR v18:usedef v17:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v19:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v20:def [v19+-*1+8 x0 f0 m0 c-]
  Lea64RM v21:def [v20+-*1+-2 x0 f0 m0 c-]
  Lea64RM v22:def [v8+-*1+2 x0 f0 m0 c-]
  Cmp64RR v22:use v21:use
  trap-if #7 #4
  Cmovcc64RM #7 v22:usedef k0.0
  Movzx32R16 p0.0:def v0:use
  Cmpxchg16MR [v4+v22*1+0 x0 f0 m0 c-] v0:use p0.0:usedef
  Mov64RR v23:def p0.0:use
  Mov32RR v24:def v23:use
  Mov64RR v25:def v18:use
  Xor64RR v25:usedef v24:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v26:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+8 x0 f0 m0 c-]
  Lea64RM v28:def [v27+-*1+-8 x0 f0 m0 c-]
  Mov64RR v29:def v8:use
  Cmp64RR v29:use v28:use
  trap-if #7 #4
  Cmovcc64RM #7 v29:usedef k0.0
  Mov64RR p0.0:def v1:use
  Cmpxchg64MR [v4+v29*1+0 x0 f0 m0 c-] v1:use p0.0:usedef
  Mov64RR v30:def p0.0:use
  Mov64RR v31:def v25:use
  Xor64RR v31:usedef v30:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v32:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v33:def [v32+-*1+8 x0 f0 m0 c-]
  Lea64RM v34:def [v33+-*1+-4 x0 f0 m0 c-]
  Mov64RR v35:def v8:use
  Cmp64RR v35:use v34:use
  trap-if #7 #4
  Cmovcc64RM #7 v35:usedef k0.0
  Mov32RR p0.0:def v1:use
  Cmpxchg32MR [v4+v35*1+0 x0 f0 m0 c-] v1:use p0.0:usedef
  Mov64RR v36:def p0.0:use
  Mov64RR v37:def v31:use
  Xor64RR v37:usedef v36:use
  Mov64RM v38:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v39:def [v38+-*1+8 x0 f0 m0 c-]
  Lea64RM v40:def [v39+-*1+-1 x0 f0 m0 c-]
  Mov64RR v41:def v8:use
  Cmp64RR v41:use v40:use
  trap-if #7 #4
  Cmovcc64RM #7 v41:usedef k0.0
  Movzx32R8 p0.0:def v1:use
  Cmpxchg8MR [v4+v41*1+0 x0 f0 m0 c-] v1:use p0.0:usedef
  Mov64RR v42:def p0.0:use
  Mov64RR v43:def v37:use
  Xor64RR v43:usedef v42:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return v43:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic unused",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  LockAdd32MR [v4+v8*1+0 x0 f0 m0 c-] v0:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v9:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v10:def [v9+-*1+8 x0 f0 m0 c-]
  Lea64RM v11:def [v10+-*1+-4 x0 f0 m0 c-]
  Mov64RR v12:def v7:use
  Cmp64RR v12:use v11:use
  trap-if #7 #4
  Cmovcc64RM #7 v12:usedef k0.0
  LockSub32MR [v4+v12*1+0 x0 f0 m0 c-] v0:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v13:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Lea64RM v15:def [v14+-*1+-4 x0 f0 m0 c-]
  Mov64RR v16:def v7:use
  Cmp64RR v16:use v15:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  LockAnd32MR [v4+v16*1+0 x0 f0 m0 c-] v0:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v17:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+8 x0 f0 m0 c-]
  Lea64RM v19:def [v18+-*1+-4 x0 f0 m0 c-]
  Lea64RM v20:def [v7+-*1+4 x0 f0 m0 c-]
  Cmp64RR v20:use v19:use
  trap-if #7 #4
  Cmovcc64RM #7 v20:usedef k0.0
  LockOr32MR [v4+v20*1+0 x0 f0 m0 c-] v0:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v21:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v22:def [v21+-*1+8 x0 f0 m0 c-]
  Lea64RM v23:def [v22+-*1+-4 x0 f0 m0 c-]
  Mov64RR v24:def v7:use
  Cmp64RR v24:use v23:use
  trap-if #7 #4
  Cmovcc64RM #7 v24:usedef k0.0
  LockXor32MR [v4+v24*1+0 x0 f0 m0 c-] v0:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v25:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+8 x0 f0 m0 c-]
  Lea64RM v27:def [v26+-*1+-4 x0 f0 m0 c-]
  Mov64RR v28:def v7:use
  Cmp64RR v28:use v27:use
  trap-if #7 #4
  Cmovcc64RM #7 v28:usedef k0.0
  Mov32RR v29:def v0:use
  Xchg32MR [v4+v28*1+0 x0 f0 m0 c-] v29:usedef
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v30:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+8 x0 f0 m0 c-]
  Lea64RM v32:def [v31+-*1+-8 x0 f0 m0 c-]
  Mov64RR v33:def v7:use
  Cmp64RR v33:use v32:use
  trap-if #7 #4
  Cmovcc64RM #7 v33:usedef k0.0
  LockAdd64MR [v4+v33*1+0 x0 f0 m0 c-] v1:use
  Mov64RM v34:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v35:def [v34+-*1+8 x0 f0 m0 c-]
  Lea64RM v36:def [v35+-*1+-1 x0 f0 m0 c-]
  Mov64RR v37:def v7:use
  Cmp64RR v37:use v36:use
  trap-if #7 #4
  Cmovcc64RM #7 v37:usedef k0.0
  LockSub8MR [v4+v37*1+0 x0 f0 m0 c-] v1:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v38:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v39:def [v38+-*1+8 x0 f0 m0 c-]
  Lea64RM v40:def [v39+-*1+-2 x0 f0 m0 c-]
  Mov64RR v41:def v7:use
  Cmp64RR v41:use v40:use
  trap-if #7 #4
  Cmovcc64RM #7 v41:usedef k0.0
  LockAnd16MR [v4+v41*1+0 x0 f0 m0 c-] v0:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v42:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v43:def [v42+-*1+8 x0 f0 m0 c-]
  Lea64RM v44:def [v43+-*1+-4 x0 f0 m0 c-]
  Mov64RR v45:def v7:use
  Cmp64RR v45:use v44:use
  trap-if #7 #4
  Cmovcc64RM #7 v45:usedef k0.0
  LockXor32MR [v4+v45*1+0 x0 f0 m0 c-] v1:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v46:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v47:def [v46+-*1+8 x0 f0 m0 c-]
  Lea64RM v48:def [v47+-*1+-4 x0 f0 m0 c-]
  Mov64RR v49:def v7:use
  Cmp64RR v49:use v48:use
  trap-if #7 #4
  Cmovcc64RM #7 v49:usedef k0.0
  Mov32RR p0.0:def v0:use
  Cmpxchg32MR [v4+v49*1+0 x0 f0 m0 c-] v0:use p0.0:usedef
  Mov64RR v50:def p0.0:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "atomic unused immediate",
      R"text(B0:
  entry #1 #1 #4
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
  LockAdd32MI8 [v3+v7*1+0 x0 f0 m0 c-] #5
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v8:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+8 x0 f0 m0 c-]
  Lea64RM v10:def [v9+-*1+-4 x0 f0 m0 c-]
  Mov64RR v11:def v6:use
  Cmp64RR v11:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  LockSub32MI8 [v3+v11*1+0 x0 f0 m0 c-] #-128
  Mov64RM v12:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v13:def [v12+-*1+8 x0 f0 m0 c-]
  Lea64RM v14:def [v13+-*1+-1 x0 f0 m0 c-]
  Mov64RR v15:def v6:use
  Cmp64RR v15:use v14:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  LockOr8MI [v3+v15*1+0 x0 f0 m0 c-] #-56
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RM v16:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v17+-*1+-2 x0 f0 m0 c-]
  Mov64RR v19:def v6:use
  Cmp64RR v19:use v18:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  LockXor16MI8 [v3+v19*1+0 x0 f0 m0 c-] #-1
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RM v20:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v21:def [v20+-*1+8 x0 f0 m0 c-]
  Lea64RM v22:def [v21+-*1+-8 x0 f0 m0 c-]
  Lea64RM v23:def [v6+-*1+8 x0 f0 m0 c-]
  Cmp64RR v23:use v22:use
  trap-if #7 #4
  Cmovcc64RM #7 v23:usedef k0.0
  LockAnd64MI8 [v3+v23*1+0 x0 f0 m0 c-] #-2
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v24:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v25:def [v24+-*1+8 x0 f0 m0 c-]
  Lea64RM v26:def [v25+-*1+-4 x0 f0 m0 c-]
  Mov64RR v27:def v6:use
  Cmp64RR v27:use v26:use
  trap-if #7 #4
  Cmovcc64RM #7 v27:usedef k0.0
  LockAdd32MI8 [v3+v27*1+0 x0 f0 m0 c-] #-1
  Mov32RI v28:def #1000
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v29:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v30:def [v29+-*1+8 x0 f0 m0 c-]
  Lea64RM v31:def [v30+-*1+-4 x0 f0 m0 c-]
  Mov64RR v32:def v6:use
  Cmp64RR v32:use v31:use
  trap-if #7 #4
  Cmovcc64RM #7 v32:usedef k0.0
  LockAdd32MR [v3+v32*1+0 x0 f0 m0 c-] v28:use
  Mov32RI v33:def #1
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RM v34:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v35:def [v34+-*1+8 x0 f0 m0 c-]
  Lea64RM v36:def [v35+-*1+-4 x0 f0 m0 c-]
  Mov64RR v37:def v6:use
  Cmp64RR v37:use v36:use
  trap-if #7 #4
  Cmovcc64RM #7 v37:usedef k0.0
  Mov64RR v38:def v33:use
  Xchg32MR [v3+v37*1+0 x0 f0 m0 c-] v38:usedef
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0x3e8 0x1
)text" },
    { "stored rmw",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Lea64RM v7:def [v6+-*1+-1 x0 f0 m0 c-]
  Lea64RM v8:def [v6+-*1+-2 x0 f0 m0 c-]
  Lea64RM v9:def [v6+-*1+-4 x0 f0 m0 c-]
  Lea64RM v10:def [v6+-*1+-8 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v11:def v0:use
  Mov64RR v12:def v11:use
  Cmp64RR v12:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v12:usedef k0.0
  Add32MR [v5+v12*1+0 x0 f0 m0 c-] v1:use
  Test32RI v0:use #7
  trap-if #5 #18
  Lea64RM v13:def [v11+-*1+8 x0 f0 m0 c-]
  Cmp64RR v13:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  And64MR [v5+v13*1+0 x0 f0 m0 c-] v2:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RR v14:def v11:use
  Cmp64RR v14:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v14:usedef k0.0
  Sub32MR [v5+v14*1+0 x0 f0 m0 c-] v1:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RR v15:def v11:use
  Cmp64RR v15:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v15:usedef k0.0
  Or32MR [v5+v15*1+0 x0 f0 m0 c-] v1:use
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RR v16:def v11:use
  Cmp64RR v16:use v10:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  Xor64MR [v5+v16*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v17:def v11:use
  Cmp64RR v17:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v17:usedef k0.0
  Add8MR [v5+v17*1+0 x0 f0 m0 c-] v1:use
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RR v18:def v11:use
  Cmp64RR v18:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v18:usedef k0.0
  And16MR [v5+v18*1+0 x0 f0 m0 c-] v2:use
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RR v19:def v11:use
  Cmp64RR v19:use v9:use
  trap-if #7 #4
  Cmovcc64RM #7 v19:usedef k0.0
  Sub32MR [v5+v19*1+0 x0 f0 m0 c-] v2:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "stored rmw parity",
      R"text(B0:
  entry #1 #2 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Add32MR [v5+v7*1+0 x0 f1 m0 c-] v1:use
  Test32RI v0:use #7
  trap-if #5 #18
  And64MR [v5+v7*1+8 x0 f1 m0 c-] v2:use
  Test32RI v0:use #3
  trap-if #5 #18
  Sub32MR [v5+v7*1+0 x0 f1 m0 c-] v1:use
  Test32RI v0:use #3
  trap-if #5 #18
  Or32MR [v5+v7*1+0 x0 f1 m0 c-] v1:use
  Test32RI v0:use #7
  trap-if #5 #18
  Xor64MR [v5+v7*1+0 x0 f1 m0 c-] v2:use
  Add8MR [v5+v7*1+0 x0 f1 m0 c-] v1:use
  Test32RI v0:use #1
  trap-if #5 #18
  And16MR [v5+v7*1+0 x0 f1 m0 c-] v2:use
  Test32RI v0:use #3
  trap-if #5 #18
  Sub32MR [v5+v7*1+0 x0 f1 m0 c-] v2:use
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "stored rmw immediate",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+-1 x0 f0 m0 c-]
  Lea64RM v6:def [v4+-*1+-2 x0 f0 m0 c-]
  Lea64RM v7:def [v4+-*1+-4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+-*1+-8 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v9:def v0:use
  Mov64RR v10:def v9:use
  Cmp64RR v10:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v10:usedef k0.0
  Add32MI8 [v3+v10*1+0 x0 f0 m0 c-] #3
  Test32RI v0:use #3
  trap-if #5 #18
  Lea64RM v11:def [v9+-*1+4 x0 f0 m0 c-]
  Cmp64RR v11:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v11:usedef k0.0
  Sub32MI8 [v3+v11*1+0 x0 f0 m0 c-] #100
  Test32RI v0:use #7
  trap-if #5 #18
  Mov64RR v12:def v9:use
  Cmp64RR v12:use v8:use
  trap-if #7 #4
  Cmovcc64RM #7 v12:usedef k0.0
  Or64MI8 [v3+v12*1+0 x0 f0 m0 c-] #-16
  Mov64RR v13:def v9:use
  Cmp64RR v13:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v13:usedef k0.0
  Xor8MI [v3+v13*1+0 x0 f0 m0 c-] #-1
  Test32RI v0:use #1
  trap-if #5 #18
  Mov64RR v14:def v9:use
  Cmp64RR v14:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v14:usedef k0.0
  And16MI8 [v3+v14*1+0 x0 f0 m0 c-] #-128
  Mov32RI v15:def #1000
  Test32RI v0:use #3
  trap-if #5 #18
  Mov64RR v16:def v9:use
  Cmp64RR v16:use v7:use
  trap-if #7 #4
  Cmovcc64RM #7 v16:usedef k0.0
  Add32MR [v3+v16*1+0 x0 f0 m0 c-] v15:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0x3e8
)text" },
    { "stored rmw immediate capped",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v5:def v0:use
  Cmp64RR v5:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v5:usedef k0.0
  Add32MI8 [v3+v5*1+0 x0 f1 m0 c-] #3
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v6:def v0:use
  Cmp64RR v6:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v6:usedef k0.0
  Sub32MI8 [v3+v6*1+4 x0 f1 m0 c-] #100
  Test32RI v0:use #7
  trap-if #5 #18
  Mov32RR v7:def v0:use
  Cmp64RR v7:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v7:usedef k0.0
  Or64MI8 [v3+v7*1+0 x0 f1 m0 c-] #-16
  Mov32RR v8:def v0:use
  Cmp64RR v8:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v8:usedef k0.0
  Xor8MI [v3+v8*1+0 x0 f1 m0 c-] #-1
  Test32RI v0:use #1
  trap-if #5 #18
  Mov32RR v9:def v0:use
  Cmp64RR v9:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v9:usedef k0.0
  And16MI8 [v3+v9*1+0 x0 f1 m0 c-] #-128
  Mov32RI v10:def #1000
  Test32RI v0:use #3
  trap-if #5 #18
  Mov32RR v11:def v0:use
  Cmp64RR v11:use v4:use
  trap-if #3 #4
  Cmovcc64RM #3 v11:usedef k0.0
  Add32MR [v3+v11*1+0 x0 f1 m0 c-] v10:use
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0x3e8
)text" },
    { "references",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "references func",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "references is null",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "references eq",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "references i31",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "references i31 get",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "references convert",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Mov64RR v5:def p0.9:use
  Jmp L1
B1:
  Mov64RM v6:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v7:def #768
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v11:use
  Mov32RI v12:def #1024
  Mov64RM v13:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v15:def v12:use
  Mov64MR [v14+-*1+0 x0 f0 m0 c-] v15:use
  Mov64RR v16:def v12:use
  Shr64RI8 v16:usedef #32
  Mov64MR [v14+-*1+8 x0 f0 m0 c-] v16:use
  Mov32RI v17:def #3072
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v20:def v17:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v17:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov32RI v22:def #768
  Mov64RM v23:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v24:def [v23+-*1+24 x0 f0 m0 c-]
  Movzx32R16 v25:def v22:use
  Mov64MR [v24+-*1+0 x0 f0 m0 c-] v25:use
  Mov64RR v26:def v22:use
  Shr64RI8 v26:usedef #32
  Mov64MR [v24+-*1+8 x0 f0 m0 c-] v26:use
  Mov32RI v27:def #3072
  Mov64RM v28:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v30:def v27:use
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v30:use
  Mov64RR v31:def v27:use
  Shr64RI8 v31:usedef #32
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v31:use
  Mov32RI v32:def #3072
  Mov64RM v33:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v34:def [v33+-*1+32 x0 f0 m0 c-]
  Movzx32R16 v35:def v32:use
  Mov64MR [v34+-*1+0 x0 f0 m0 c-] v35:use
  Mov64RR v36:def v32:use
  Shr64RI8 v36:usedef #32
  Mov64MR [v34+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RM v37:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v38:def [v37+-*1+4 x0 f0 m0 c-]
  Shl64RI8 v38:usedef #32
  Or64RI v38:usedef #1
  Mov64RM v39:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Movzx32R16 v41:def v38:use
  Mov64MR [v40+-*1+0 x0 f0 m0 c-] v41:use
  Mov64RR v42:def v38:use
  Shr64RI8 v42:usedef #32
  Mov64MR [v40+-*1+8 x0 f0 m0 c-] v42:use
  Mov32RR v43:def v5:use
  And32RI v43:usedef #2147483647
  Shl64RI8 v43:usedef #32
  Or64RI v43:usedef #1798
  Mov64RM v44:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v45:def [v44+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v46:def v43:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v43:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v3:use
  And64RI v48:usedef #-65281
  Mov32RI v49:def #1792
  Mov32RI v50:def #3072
  Test8RR v3:use v3:use
  Cmovcc32RR #4 v49:usedef v50:use
  Or64RR v48:usedef v49:use
  Mov64RM v51:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+16 x0 f0 m0 c-]
  Movzx32R16 v53:def v48:use
  Mov64MR [v52+-*1+0 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v48:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v52+-*1+8 x0 f0 m0 c-] v54:use
  Mov64RR v55:def v0:use
  And64RI v55:usedef #-65281
  Mov32RI v56:def #256
  Mov32RI v57:def #1024
  Test8RR v0:use v0:use
  Cmovcc32RR #4 v56:usedef v57:use
  Or64RR v55:usedef v56:use
  Mov64RM v58:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Movzx32R16 v60:def v55:use
  Mov64MR [v59+-*1+0 x0 f0 m0 c-] v60:use
  Mov64RR v61:def v55:use
  Shr64RI8 v61:usedef #32
  Mov64MR [v59+-*1+8 x0 f0 m0 c-] v61:use
  Test8RR v0:use v0:use
  Setcc8R #4 v62:def
  Movzx32R8 v63:def v62:use
  Test8RR v4:use v4:use
  Setcc8R #4 v64:def
  Movzx32R8 v65:def v64:use
  Lea32RM v66:def [v63+v65*1+0 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  And64RI v67:usedef #-65281
  Mov64RR v68:def v1:use
  And64RI v68:usedef #-65281
  Cmp64RR v67:use v68:use
  Setcc8R #4 v69:def
  Movzx32R8 v70:def v69:use
  Lea32RM v71:def [v66+v70*1+0 x0 f0 m0 c-]
  Test8RR v2:use v2:use
  trap-if #4 #26
  Mov64RR v72:def v2:use
  Shr64RI8 v72:usedef #32
  Shl32RI8 v72:usedef #1
  Sar32RI8 v72:usedef #1
  Lea32RM v73:def [v71+v72*1+0 x0 f0 m0 c-]
  Mov64RR v74:def v2:use
  Shr64RI8 v74:usedef #32
  Lea32RM v75:def [v73+v74*1+0 x0 f0 m0 c-]
  return v75:use #0 #0 #0 #0
constants:
register constants: 0x300 0x400 0xc00 0x300 0xc00 0xc00
)text" },
    { "dispatch type",
      R"text(B0:
  entry #1 #1 #5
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
  Mov32RI v15:def #1
  Mov64RM v16:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+0 x0 f0 m0 c-]
  Mov64RR v18:def v3:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v17+v18*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v16+-*1+8 x0 f0 m0 c-]
  trap-if-subject #3 #6 v3:use
  Cmovcc64RM #3 v19:usedef k0.0
  Mov32RR v20:def v0:use
  Mov64RM v21:def [v19+-*1+8 x0 f0 m0 c-]
  Test64RR v21:use v21:use
  trap-if-subject #4 #7 v20:use
  Mov64RM v22:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v23:def [v22+-*1+4 x0 f0 m0 c-]
  Cmp32RM v23:use [v21+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Mov64RR v25:def p0.14:use
  call-dispatched v21:use v15:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v26:def #0 #0 #0 #1 #1 #0
  restore-instance-context v25:use
  Mov64RM v27:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v28:def [v13+v26*1+0 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v28:use #0 #0 #0 #0
constants: 0x0
register constants: 0x1
)text" },
    { "dispatch type id",
      R"text(B0:
  entry #1 #1 #5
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
  Mov32RI v15:def #1
  Mov64RM v16:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+0 x0 f0 m0 c-]
  Mov64RR v18:def v3:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v17+v18*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v16+-*1+8 x0 f0 m0 c-]
  trap-if-subject #3 #6 v3:use
  Mov32RR v20:def v0:use
  Mov64RM v21:def [v19+-*1+8 x0 f0 m0 c-]
  Test64RR v21:use v21:use
  trap-if-subject #4 #7 v20:use
  Mov64RM v22:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v23:def [v22+-*1+4 x0 f0 m0 c-]
  Cmp32RM v23:use [v21+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Mov64RR v25:def p0.14:use
  call-dispatched v21:use v15:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v26:def #0 #0 #0 #1 #1 #0
  restore-instance-context v25:use
  Mov64RM v27:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v28:def [v13+v26*1+0 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v28:use #0 #0 #0 #0
constants:
register constants: 0x1
)text" },
    { "tables on",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RM v7:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v6:use
  Shl64RI8 v8:usedef #4
  Lea64RM v9:def [v7+v8*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v5+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v9:usedef k0.0
  Mov64RM v10:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v11:def v1:use
  Shr64RI8 v11:usedef #32
  Lea64RM v12:def [-+v11*4+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+v12*8+0 x0 f0 m0 c-]
  Cmp32RM v11:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v13:usedef k0.0
  Movzx32R8 v14:def v1:use
  Cmp32RI8 v14:use #1
  Cmovcc64RM #5 v13:usedef k0.0
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v13:use
  Mov64RM v15:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+0 x0 f0 m0 c-]
  Mov64RR v18:def v6:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v17+v18*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v16+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v19:usedef k0.0
  Mov64RM v20:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v21:def v2:use
  Shr64RI8 v21:usedef #32
  Lea64RM v22:def [-+v21*4+0 x0 f0 m0 c-]
  Lea64RM v23:def [v20+v22*8+0 x0 f0 m0 c-]
  Cmp32RM v21:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v23:usedef k0.0
  Movzx32R8 v24:def v2:use
  Cmp32RI8 v24:use #1
  Cmovcc64RM #5 v23:usedef k0.0
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v23:use
  Mov64RM v25:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+0 x0 f0 m0 c-]
  Mov64RR v28:def v3:use
  Shl64RI8 v28:usedef #4
  Lea64RM v29:def [v27+v28*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v26+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v29:usedef k0.0
  Mov64RM v30:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v31:def v1:use
  Shr64RI8 v31:usedef #32
  Lea64RM v32:def [-+v31*4+0 x0 f0 m0 c-]
  Lea64RM v33:def [v30+v32*8+0 x0 f0 m0 c-]
  Cmp32RM v31:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v33:usedef k0.0
  Movzx32R8 v34:def v1:use
  Cmp32RI8 v34:use #1
  Cmovcc64RM #5 v33:usedef k0.0
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v33:use
  Mov64RM v35:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov64RR v38:def v6:use
  Shl64RI8 v38:usedef #4
  Lea64RM v39:def [v37+v38*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v36+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v39:usedef k0.0
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+16 x0 f0 m0 c-]
  Mov64RM v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov64RR v44:def v3:use
  Shl64RI8 v44:usedef #4
  Lea64RM v45:def [v43+v44*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v42+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v45:usedef k0.0
  Mov64RM v46:def [v45+-*1+0 x0 f0 m0 c-]
  Mov64RM v47:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v48:def [v47+-*1+8 x0 f0 m0 c-]
  Mov32RR v49:def v48:use
  Mov64RM v50:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+8 x0 f0 m0 c-]
  Mov32RR v53:def v52:use
  Lea32RM v54:def [v49+v53*1+0 x0 f0 m0 c-]
  Mov64RR v55:def v54:use
  Mov64RM v56:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v57:def [v56+-*1+16 x0 f0 m0 c-]
  Mov64RM v58:def [v57+-*1+8 x0 f0 m0 c-]
  Lea64RM v59:def [v55+v58*1+0 x0 f0 m0 c-]
  return v59:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "tables off",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RM v7:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v6:use
  Shl64RI8 v8:usedef #4
  Lea64RM v9:def [v7+v8*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v5+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v10:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v11:def v1:use
  Shr64RI8 v11:usedef #32
  Lea64RM v12:def [-+v11*4+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+v12*8+0 x0 f0 m0 c-]
  Movzx32R8 v14:def v1:use
  Cmp32RI8 v14:use #1
  Cmovcc64RM #5 v13:usedef k0.0
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v13:use
  Mov64RM v15:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+0 x0 f0 m0 c-]
  Mov64RR v18:def v6:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v17+v18*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v16+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v20:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v21:def v2:use
  Shr64RI8 v21:usedef #32
  Lea64RM v22:def [-+v21*4+0 x0 f0 m0 c-]
  Lea64RM v23:def [v20+v22*8+0 x0 f0 m0 c-]
  Movzx32R8 v24:def v2:use
  Cmp32RI8 v24:use #1
  Cmovcc64RM #5 v23:usedef k0.0
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v23:use
  Mov64RM v25:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+0 x0 f0 m0 c-]
  Mov64RR v28:def v3:use
  Shl64RI8 v28:usedef #4
  Lea64RM v29:def [v27+v28*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v26+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v30:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v31:def v1:use
  Shr64RI8 v31:usedef #32
  Lea64RM v32:def [-+v31*4+0 x0 f0 m0 c-]
  Lea64RM v33:def [v30+v32*8+0 x0 f0 m0 c-]
  Movzx32R8 v34:def v1:use
  Cmp32RI8 v34:use #1
  Cmovcc64RM #5 v33:usedef k0.0
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v33:use
  Mov64RM v35:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov64RR v38:def v6:use
  Shl64RI8 v38:usedef #4
  Lea64RM v39:def [v37+v38*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v36+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+16 x0 f0 m0 c-]
  Mov64RM v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov64RR v44:def v3:use
  Shl64RI8 v44:usedef #4
  Lea64RM v45:def [v43+v44*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v42+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Mov64RM v46:def [v45+-*1+0 x0 f0 m0 c-]
  Mov64RM v47:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v48:def [v47+-*1+8 x0 f0 m0 c-]
  Mov32RR v49:def v48:use
  Mov64RM v50:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+8 x0 f0 m0 c-]
  Mov32RR v53:def v52:use
  Lea32RM v54:def [v49+v53*1+0 x0 f0 m0 c-]
  Mov64RR v55:def v54:use
  Mov64RM v56:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v57:def [v56+-*1+16 x0 f0 m0 c-]
  Mov64RM v58:def [v57+-*1+8 x0 f0 m0 c-]
  Lea64RM v59:def [v55+v58*1+0 x0 f0 m0 c-]
  return v59:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "tables load",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RM v7:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v6:use
  Shl64RI8 v8:usedef #4
  Lea64RM v9:def [v7+v8*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v5+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v9:usedef k0.0
  Mov64RM v10:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v11:def v1:use
  Shr64RI8 v11:usedef #32
  Lea64RM v12:def [-+v11*4+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+v12*8+0 x0 f0 m0 c-]
  Cmp32RM v11:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v13:usedef k0.0
  Movzx32R8 v14:def v1:use
  Cmp32RI8 v14:use #1
  Cmovcc64RM #5 v13:usedef k0.0
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v13:use
  Mov64RM v15:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+0 x0 f0 m0 c-]
  Mov64RR v18:def v6:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v17+v18*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v16+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v19:usedef k0.0
  Mov64RM v20:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v21:def v2:use
  Shr64RI8 v21:usedef #32
  Lea64RM v22:def [-+v21*4+0 x0 f0 m0 c-]
  Lea64RM v23:def [v20+v22*8+0 x0 f0 m0 c-]
  Cmp32RM v21:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v23:usedef k0.0
  Movzx32R8 v24:def v2:use
  Cmp32RI8 v24:use #1
  Cmovcc64RM #5 v23:usedef k0.0
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v23:use
  Mov64RM v25:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+0 x0 f0 m0 c-]
  Mov64RR v28:def v3:use
  Shl64RI8 v28:usedef #4
  Lea64RM v29:def [v27+v28*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v26+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v29:usedef k0.0
  Mov64RM v30:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v31:def v1:use
  Shr64RI8 v31:usedef #32
  Lea64RM v32:def [-+v31*4+0 x0 f0 m0 c-]
  Lea64RM v33:def [v30+v32*8+0 x0 f0 m0 c-]
  Cmp32RM v31:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v33:usedef k0.0
  Movzx32R8 v34:def v1:use
  Cmp32RI8 v34:use #1
  Cmovcc64RM #5 v33:usedef k0.0
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v33:use
  Mov64RM v35:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov64RR v38:def v6:use
  Shl64RI8 v38:usedef #4
  Lea64RM v39:def [v37+v38*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v36+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v39:usedef k0.0
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+16 x0 f0 m0 c-]
  Mov64RM v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov64RR v44:def v3:use
  Shl64RI8 v44:usedef #4
  Lea64RM v45:def [v43+v44*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v42+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v45:usedef k0.0
  Mov64RM v46:def [v45+-*1+0 x0 f0 m0 c-]
  Mov64RM v47:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v48:def [v47+-*1+8 x0 f0 m0 c-]
  Mov32RR v49:def v48:use
  Mov64RM v50:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+8 x0 f0 m0 c-]
  Mov32RR v53:def v52:use
  Lea32RM v54:def [v49+v53*1+0 x0 f0 m0 c-]
  Mov64RR v55:def v54:use
  Mov64RM v56:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v57:def [v56+-*1+16 x0 f0 m0 c-]
  Mov64RM v58:def [v57+-*1+8 x0 f0 m0 c-]
  Lea64RM v59:def [v55+v58*1+0 x0 f0 m0 c-]
  return v59:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "tables size",
      R"text(B0:
  entry #1 #2 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RM v7:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RR v8:def v6:use
  Shl64RI8 v8:usedef #4
  Lea64RM v9:def [v7+v8*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v5+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v9:usedef k0.0
  Mov64RM v10:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v9+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v11:def v1:use
  Shr64RI8 v11:usedef #32
  Lea64RM v12:def [-+v11*4+0 x0 f0 m0 c-]
  Lea64RM v13:def [v10+v12*8+0 x0 f0 m0 c-]
  Cmp32RM v11:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v13:usedef k0.0
  Movzx32R8 v14:def v1:use
  Cmp32RI8 v14:use #1
  Cmovcc64RM #5 v13:usedef k0.0
  Mov64MR [v9+-*1+8 x0 f0 m0 c-] v13:use
  Mov64RM v15:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+0 x0 f0 m0 c-]
  Mov64RR v18:def v6:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v17+v18*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v16+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v19:usedef k0.0
  Mov64RM v20:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v2:use
  Mov64RR v21:def v2:use
  Shr64RI8 v21:usedef #32
  Lea64RM v22:def [-+v21*4+0 x0 f0 m0 c-]
  Lea64RM v23:def [v20+v22*8+0 x0 f0 m0 c-]
  Cmp32RM v21:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v23:usedef k0.0
  Movzx32R8 v24:def v2:use
  Cmp32RI8 v24:use #1
  Cmovcc64RM #5 v23:usedef k0.0
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v23:use
  Mov64RM v25:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v26:def [v25+-*1+16 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+0 x0 f0 m0 c-]
  Mov64RR v28:def v3:use
  Shl64RI8 v28:usedef #4
  Lea64RM v29:def [v27+v28*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v26+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v29:usedef k0.0
  Mov64RM v30:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v29+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RR v31:def v1:use
  Shr64RI8 v31:usedef #32
  Lea64RM v32:def [-+v31*4+0 x0 f0 m0 c-]
  Lea64RM v33:def [v30+v32*8+0 x0 f0 m0 c-]
  Cmp32RM v31:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v33:usedef k0.0
  Movzx32R8 v34:def v1:use
  Cmp32RI8 v34:use #1
  Cmovcc64RM #5 v33:usedef k0.0
  Mov64MR [v29+-*1+8 x0 f0 m0 c-] v33:use
  Mov64RM v35:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+8 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov64RR v38:def v6:use
  Shl64RI8 v38:usedef #4
  Lea64RM v39:def [v37+v38*1+0 x0 f0 m0 c-]
  Cmp64RM v6:use [v36+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v39:usedef k0.0
  Mov64RM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+16 x0 f0 m0 c-]
  Mov64RM v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov64RR v44:def v3:use
  Shl64RI8 v44:usedef #4
  Lea64RM v45:def [v43+v44*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v42+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v45:usedef k0.0
  Mov64RM v46:def [v45+-*1+0 x0 f0 m0 c-]
  Mov64RM v47:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v48:def [v47+-*1+8 x0 f0 m0 c-]
  Mov32RR v49:def v48:use
  Mov64RM v50:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+8 x0 f0 m0 c-]
  Mov32RR v53:def v52:use
  Lea32RM v54:def [v49+v53*1+0 x0 f0 m0 c-]
  Mov64RR v55:def v54:use
  Mov64RM v56:def [p0.14+-*1+16 x0 f0 m0 c-]
  Mov64RM v57:def [v56+-*1+16 x0 f0 m0 c-]
  Mov64RM v58:def [v57+-*1+8 x0 f0 m0 c-]
  Lea64RM v59:def [v55+v58*1+0 x0 f0 m0 c-]
  return v59:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "globals",
      R"text(B0:
  entry #1 #2 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Mov64RR v6:def p0.1:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32MR [v9+-*1+0 x0 f0 m0 c-] v0:use
  Mov64RM v10:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Mov64MR [v11+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RM v12:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v13:def [v12+-*1+16 x0 f0 m0 c-]
  MovssMR [v13+-*1+0 x0 f0 m0 c-] v2:use
  Mov64RM v14:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v15:def [v14+-*1+24 x0 f0 m0 c-]
  MovsdMR [v15+-*1+0 x0 f0 m0 c-] v3:use
  Mov64RM v16:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+32 x0 f0 m0 c-]
  MovdquMR [v17+-*1+0 x0 f0 m0 c-] v4:use
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+40 x0 f0 m0 c-]
  Movzx32R16 v20:def v5:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v5:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov64RM v22:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v23:def [v22+-*1+48 x0 f0 m0 c-]
  Movzx32R16 v24:def v6:use
  Mov64MR [v23+-*1+0 x0 f0 m0 c-] v24:use
  Mov64RR v25:def v6:use
  Shr64RI8 v25:usedef #32
  Mov64MR [v23+-*1+8 x0 f0 m0 c-] v25:use
  Mov64RM v26:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+0 x0 f0 m0 c-]
  Mov32RM v28:def [v27+-*1+0 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v30:def [v29+-*1+8 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+0 x0 f0 m0 c-]
  Mov64RM v32:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v33:def [v32+-*1+16 x0 f0 m0 c-]
  MovssRM v34:def [v33+-*1+0 x0 f0 m0 c-]
  Mov64RM v35:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+24 x0 f0 m0 c-]
  MovsdRM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov64RM v38:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v39:def [v38+-*1+32 x0 f0 m0 c-]
  MovdquRM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+40 x0 f0 m0 c-]
  Movzx32M16 v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov32RM v44:def [v42+-*1+8 x0 f0 m0 c-]
  Shl64RI8 v44:usedef #32
  Or64RR v43:usedef v44:use
  Mov64RM v46:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v47:def [v46+-*1+48 x0 f0 m0 c-]
  Movzx32M16 v48:def [v47+-*1+0 x0 f0 m0 c-]
  Mov32RM v49:def [v47+-*1+8 x0 f0 m0 c-]
  Shl64RI8 v49:usedef #32
  Or64RR v48:usedef v49:use
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "globals stored",
      R"text(B0:
  entry #1 #2 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Mov64RR v6:def p0.1:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32MR [v9+-*1+0 x0 f0 m0 c-] v0:use
  Mov64RM v10:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v11:def [v10+-*1+8 x0 f0 m0 c-]
  Mov64MR [v11+-*1+0 x0 f0 m0 c-] v1:use
  Mov64RM v12:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v13:def [v12+-*1+16 x0 f0 m0 c-]
  MovssMR [v13+-*1+0 x0 f0 m0 c-] v2:use
  Mov64RM v14:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v15:def [v14+-*1+24 x0 f0 m0 c-]
  MovsdMR [v15+-*1+0 x0 f0 m0 c-] v3:use
  Mov64RM v16:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v17:def [v16+-*1+32 x0 f0 m0 c-]
  MovdquMR [v17+-*1+0 x0 f0 m0 c-] v4:use
  Mov64RM v18:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v19:def [v18+-*1+40 x0 f0 m0 c-]
  Movzx32R16 v20:def v5:use
  Mov64MR [v19+-*1+0 x0 f0 m0 c-] v20:use
  Mov64RR v21:def v5:use
  Shr64RI8 v21:usedef #32
  Mov64MR [v19+-*1+8 x0 f0 m0 c-] v21:use
  Mov64RM v22:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v23:def [v22+-*1+48 x0 f0 m0 c-]
  Movzx32R16 v24:def v6:use
  Mov64MR [v23+-*1+0 x0 f0 m0 c-] v24:use
  Mov64RR v25:def v6:use
  Shr64RI8 v25:usedef #32
  Mov64MR [v23+-*1+8 x0 f0 m0 c-] v25:use
  Mov64RM v26:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v27:def [v26+-*1+0 x0 f0 m0 c-]
  Mov32RM v28:def [v27+-*1+0 x0 f0 m0 c-]
  Mov64RM v29:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v30:def [v29+-*1+8 x0 f0 m0 c-]
  Mov64RM v31:def [v30+-*1+0 x0 f0 m0 c-]
  Mov64RM v32:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v33:def [v32+-*1+16 x0 f0 m0 c-]
  MovssRM v34:def [v33+-*1+0 x0 f0 m0 c-]
  Mov64RM v35:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v36:def [v35+-*1+24 x0 f0 m0 c-]
  MovsdRM v37:def [v36+-*1+0 x0 f0 m0 c-]
  Mov64RM v38:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v39:def [v38+-*1+32 x0 f0 m0 c-]
  MovdquRM v40:def [v39+-*1+0 x0 f0 m0 c-]
  Mov64RM v41:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+40 x0 f0 m0 c-]
  Movzx32M16 v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov32RM v44:def [v42+-*1+8 x0 f0 m0 c-]
  Shl64RI8 v44:usedef #32
  Or64RR v43:usedef v44:use
  Mov64RM v46:def [p0.14+-*1+24 x0 f0 m0 c-]
  Mov64RM v47:def [v46+-*1+48 x0 f0 m0 c-]
  Movzx32M16 v48:def [v47+-*1+0 x0 f0 m0 c-]
  Mov32RM v49:def [v47+-*1+8 x0 f0 m0 c-]
  Shl64RI8 v49:usedef #32
  Or64RR v48:usedef v49:use
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "fields on",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  MovapsRR v4:def p1.0:use
  MovapsRR v5:def p1.1:use
  MovapsRR v6:def p1.2:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #24
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Mov64RR v12:def v0:use
  Shr64RI8 v12:usedef #32
  Mov32RR v13:def v12:use
  Sub32RR v13:usedef v10:use
  Lea64RM v14:def [v13+-*1+12 x0 f0 m0 c-]
  Cmp64RR v14:use v11:use
  trap-if #7 #28
  Mov32MR [v9+v12*1+8 x0 f0 m0 c-] v1:use
  Lea64RM v15:def [v13+-*1+24 x0 f0 m0 c-]
  Cmp64RR v15:use v11:use
  trap-if #7 #28
  Mov64MR [v9+v12*1+16 x0 f0 m0 c-] v2:use
  Lea64RM v16:def [v13+-*1+25 x0 f0 m0 c-]
  Cmp64RR v16:use v11:use
  trap-if #7 #28
  Mov8MR [v9+v12*1+24 x0 f0 m0 c-] v1:use
  Lea64RM v17:def [v13+-*1+28 x0 f0 m0 c-]
  Cmp64RR v17:use v11:use
  trap-if #7 #28
  Mov16MR [v9+v12*1+26 x0 f0 m0 c-] v1:use
  Lea64RM v18:def [v13+-*1+40 x0 f0 m0 c-]
  Cmp64RR v18:use v11:use
  trap-if #7 #28
  MovsdMR [v9+v12*1+32 x0 f0 m0 c-] v4:use
  Lea64RM v19:def [v13+-*1+48 x0 f0 m0 c-]
  Cmp64RR v19:use v11:use
  trap-if #7 #28
  Mov64MR [v9+v12*1+40 x0 f0 m0 c-] v3:use
  Lea64RM v20:def [v13+-*1+64 x0 f0 m0 c-]
  Cmp64RR v20:use v11:use
  trap-if #7 #28
  MovdquMR [v9+v12*1+48 x0 f0 m0 c-] v5:use
  Lea64RM v21:def [v13+-*1+68 x0 f0 m0 c-]
  Cmp64RR v21:use v11:use
  trap-if #7 #28
  MovssMR [v9+v12*1+64 x0 f0 m0 c-] v6:use
  Mov64RM v22:def [v9+v12*1+16 x0 f0 m0 c-]
  Movsx32M8 v23:def [v9+v12*1+24 x0 f0 m0 c-]
  Movzx32M16 v24:def [v9+v12*1+26 x0 f0 m0 c-]
  Movsx32M16 v25:def [v9+v12*1+26 x0 f0 m0 c-]
  Movzx32M8 v26:def [v9+v12*1+24 x0 f0 m0 c-]
  MovsdRM v27:def [v9+v12*1+32 x0 f0 m0 c-]
  Mov64RM v28:def [v9+v12*1+40 x0 f0 m0 c-]
  MovdquRM v29:def [v9+v12*1+48 x0 f0 m0 c-]
  MovssRM v30:def [v9+v12*1+64 x0 f0 m0 c-]
  Mov32RM v31:def [v9+v12*1+8 x0 f0 m0 c-]
  return v31:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "fields off",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  MovapsRR v4:def p1.0:use
  MovapsRR v5:def p1.1:use
  MovapsRR v6:def p1.2:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #24
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Mov64RR v12:def v0:use
  Shr64RI8 v12:usedef #32
  Mov32RR v13:def v12:use
  Sub32RR v13:usedef v10:use
  Lea64RM v14:def [v13+-*1+12 x0 f0 m0 c-]
  Cmp64RR v14:use v11:use
  trap-if #7 #28
  Mov32MR [v9+v12*1+8 x0 f0 m0 c-] v1:use
  Lea64RM v15:def [v13+-*1+24 x0 f0 m0 c-]
  Cmp64RR v15:use v11:use
  trap-if #7 #28
  Mov64MR [v9+v12*1+16 x0 f0 m0 c-] v2:use
  Lea64RM v16:def [v13+-*1+25 x0 f0 m0 c-]
  Cmp64RR v16:use v11:use
  trap-if #7 #28
  Mov8MR [v9+v12*1+24 x0 f0 m0 c-] v1:use
  Lea64RM v17:def [v13+-*1+28 x0 f0 m0 c-]
  Cmp64RR v17:use v11:use
  trap-if #7 #28
  Mov16MR [v9+v12*1+26 x0 f0 m0 c-] v1:use
  Lea64RM v18:def [v13+-*1+40 x0 f0 m0 c-]
  Cmp64RR v18:use v11:use
  trap-if #7 #28
  MovsdMR [v9+v12*1+32 x0 f0 m0 c-] v4:use
  Lea64RM v19:def [v13+-*1+48 x0 f0 m0 c-]
  Cmp64RR v19:use v11:use
  trap-if #7 #28
  Mov64MR [v9+v12*1+40 x0 f0 m0 c-] v3:use
  Lea64RM v20:def [v13+-*1+64 x0 f0 m0 c-]
  Cmp64RR v20:use v11:use
  trap-if #7 #28
  MovdquMR [v9+v12*1+48 x0 f0 m0 c-] v5:use
  Lea64RM v21:def [v13+-*1+68 x0 f0 m0 c-]
  Cmp64RR v21:use v11:use
  trap-if #7 #28
  MovssMR [v9+v12*1+64 x0 f0 m0 c-] v6:use
  Mov64RM v22:def [v9+v12*1+16 x0 f0 m0 c-]
  Movsx32M8 v23:def [v9+v12*1+24 x0 f0 m0 c-]
  Movzx32M16 v24:def [v9+v12*1+26 x0 f0 m0 c-]
  Movsx32M16 v25:def [v9+v12*1+26 x0 f0 m0 c-]
  Movzx32M8 v26:def [v9+v12*1+24 x0 f0 m0 c-]
  MovsdRM v27:def [v9+v12*1+32 x0 f0 m0 c-]
  Mov64RM v28:def [v9+v12*1+40 x0 f0 m0 c-]
  MovdquRM v29:def [v9+v12*1+48 x0 f0 m0 c-]
  MovssRM v30:def [v9+v12*1+64 x0 f0 m0 c-]
  Mov32RM v31:def [v9+v12*1+8 x0 f0 m0 c-]
  return v31:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "fields heap",
      R"text(B0:
  entry #1 #2 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  MovapsRR v4:def p1.0:use
  MovapsRR v5:def p1.1:use
  MovapsRR v6:def p1.2:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #24
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Mov64RR v12:def v0:use
  Shr64RI8 v12:usedef #32
  Mov32RR v13:def v12:use
  Sub32RR v13:usedef v10:use
  Lea64RM v14:def [v13+-*1+12 x0 f0 m0 c-]
  Cmp64RR v14:use v11:use
  trap-if #7 #28
  Mov32MR [v9+v12*1+8 x0 f0 m0 c-] v1:use
  Lea64RM v15:def [v13+-*1+24 x0 f0 m0 c-]
  Cmp64RR v15:use v11:use
  trap-if #7 #28
  Mov64MR [v9+v12*1+16 x0 f0 m0 c-] v2:use
  Lea64RM v16:def [v13+-*1+25 x0 f0 m0 c-]
  Cmp64RR v16:use v11:use
  trap-if #7 #28
  Mov8MR [v9+v12*1+24 x0 f0 m0 c-] v1:use
  Lea64RM v17:def [v13+-*1+28 x0 f0 m0 c-]
  Cmp64RR v17:use v11:use
  trap-if #7 #28
  Mov16MR [v9+v12*1+26 x0 f0 m0 c-] v1:use
  Lea64RM v18:def [v13+-*1+40 x0 f0 m0 c-]
  Cmp64RR v18:use v11:use
  trap-if #7 #28
  MovsdMR [v9+v12*1+32 x0 f0 m0 c-] v4:use
  Lea64RM v19:def [v13+-*1+48 x0 f0 m0 c-]
  Cmp64RR v19:use v11:use
  trap-if #7 #28
  Mov64MR [v9+v12*1+40 x0 f0 m0 c-] v3:use
  Lea64RM v20:def [v13+-*1+64 x0 f0 m0 c-]
  Cmp64RR v20:use v11:use
  trap-if #7 #28
  MovdquMR [v9+v12*1+48 x0 f0 m0 c-] v5:use
  Lea64RM v21:def [v13+-*1+68 x0 f0 m0 c-]
  Cmp64RR v21:use v11:use
  trap-if #7 #28
  MovssMR [v9+v12*1+64 x0 f0 m0 c-] v6:use
  Mov64RM v22:def [v9+v12*1+16 x0 f0 m0 c-]
  Movsx32M8 v23:def [v9+v12*1+24 x0 f0 m0 c-]
  Movzx32M16 v24:def [v9+v12*1+26 x0 f0 m0 c-]
  Movsx32M16 v25:def [v9+v12*1+26 x0 f0 m0 c-]
  Movzx32M8 v26:def [v9+v12*1+24 x0 f0 m0 c-]
  MovsdRM v27:def [v9+v12*1+32 x0 f0 m0 c-]
  Mov64RM v28:def [v9+v12*1+40 x0 f0 m0 c-]
  MovdquRM v29:def [v9+v12*1+48 x0 f0 m0 c-]
  MovssRM v30:def [v9+v12*1+64 x0 f0 m0 c-]
  Mov32RM v31:def [v9+v12*1+8 x0 f0 m0 c-]
  return v31:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "two fields",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #24
  Mov64RM v2:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov32RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [v2+-*1+16 x0 f0 m0 c-]
  Mov64RR v6:def v0:use
  Shr64RI8 v6:usedef #32
  Mov32RR v7:def v6:use
  Sub32RR v7:usedef v4:use
  Lea64RM v8:def [v7+-*1+12 x0 f0 m0 c-]
  Cmp64RR v8:use v5:use
  trap-if #7 #28
  Mov32RM v9:def [v3+v6*1+8 x0 f0 m0 c-]
  Mov64RR v10:def v9:use
  Lea64RM v11:def [v7+-*1+24 x0 f0 m0 c-]
  Cmp64RR v11:use v5:use
  trap-if #7 #28
  Mov64RM v12:def [v3+v6*1+16 x0 f0 m0 c-]
  Lea64RM v13:def [v10+v12*1+0 x0 f0 m0 c-]
  return v13:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "nullable field",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #24
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov32RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov64RM v6:def [v3+-*1+16 x0 f0 m0 c-]
  Mov64RR v7:def v0:use
  Shr64RI8 v7:usedef #32
  Mov32RR v8:def v7:use
  Sub32RR v8:usedef v5:use
  Lea64RM v9:def [v8+-*1+12 x0 f0 m0 c-]
  Cmp64RR v9:use v6:use
  trap-if #7 #28
  Mov32RM v10:def [v4+v7*1+8 x0 f0 m0 c-]
  Test8RR v1:use v1:use
  trap-if #4 #24
  Mov64RR v11:def v1:use
  Shr64RI8 v11:usedef #32
  Mov32RR v12:def v11:use
  Sub32RR v12:usedef v5:use
  Lea64RM v13:def [v12+-*1+12 x0 f0 m0 c-]
  Cmp64RR v13:use v6:use
  trap-if #7 #28
  Mov32MR [v4+v11*1+8 x0 f0 m0 c-] v10:use
  Mov32RM v14:def [v4+v11*1+8 x0 f0 m0 c-]
  return v14:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "arrays on",
      R"text(B0:
  entry #1 #2 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov32RR v14:def v1:use
  Cmp32RR v14:use v13:use
  trap-if #3 #23
  Cmovcc64RM #3 v14:usedef k0.0
  Lea64RM v15:def [v11+v14*4+20 x0 f0 m0 c-]
  Cmp64RR v15:use v9:use
  trap-if #7 #28
  Lea64RM v16:def [v7+v14*4+0 x0 f0 m0 c-]
  Mov32MR [v16+v10*1+16 x0 f0 m0 c-] v1:use
  Test8RR v2:use v2:use
  trap-if #4 #25
  Mov64RR v17:def v2:use
  Shr64RI8 v17:usedef #32
  Mov32RR v18:def v17:use
  Sub32RR v18:usedef v8:use
  Lea64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RM v20:def [v7+v17*1+8 x0 f0 m0 c-]
  Mov32RR v21:def v1:use
  Cmp32RR v21:use v20:use
  trap-if #3 #23
  Cmovcc64RM #3 v21:usedef k0.0
  Lea64RM v22:def [v18+v21*1+17 x0 f0 m0 c-]
  Cmp64RR v22:use v9:use
  trap-if #7 #28
  Lea64RM v23:def [v7+v21*1+0 x0 f0 m0 c-]
  Mov8MR [v23+v17*1+16 x0 f0 m0 c-] v1:use
  Test8RR v3:use v3:use
  trap-if #4 #25
  Mov64RR v24:def v3:use
  Shr64RI8 v24:usedef #32
  Mov32RR v25:def v24:use
  Sub32RR v25:usedef v8:use
  Lea64RM v26:def [v25+-*1+16 x0 f0 m0 c-]
  Cmp64RR v26:use v9:use
  trap-if #7 #28
  Mov32RM v27:def [v7+v24*1+8 x0 f0 m0 c-]
  Mov32RR v28:def v1:use
  Cmp32RR v28:use v27:use
  trap-if #3 #23
  Cmovcc64RM #3 v28:usedef k0.0
  Lea64RM v29:def [v25+v28*8+24 x0 f0 m0 c-]
  Cmp64RR v29:use v9:use
  trap-if #7 #28
  Lea64RM v30:def [v7+v28*8+0 x0 f0 m0 c-]
  Mov64MR [v30+v24*1+16 x0 f0 m0 c-] v4:use
  Mov32RR v31:def v1:use
  Cmp32RR v31:use v20:use
  trap-if #3 #23
  Cmovcc64RM #3 v31:usedef k0.0
  Lea64RM v32:def [v18+v31*1+17 x0 f0 m0 c-]
  Cmp64RR v32:use v9:use
  trap-if #7 #28
  Lea64RM v33:def [v7+v31*1+0 x0 f0 m0 c-]
  Movsx32M8 v34:def [v33+v17*1+16 x0 f0 m0 c-]
  Mov32RR v35:def v1:use
  Cmp32RR v35:use v27:use
  trap-if #3 #23
  Cmovcc64RM #3 v35:usedef k0.0
  Lea64RM v36:def [v25+v35*8+24 x0 f0 m0 c-]
  Cmp64RR v36:use v9:use
  trap-if #7 #28
  Lea64RM v37:def [v7+v35*8+0 x0 f0 m0 c-]
  Mov64RM v38:def [v37+v24*1+16 x0 f0 m0 c-]
  Mov32RR v39:def v1:use
  Cmp32RR v39:use v20:use
  trap-if #3 #23
  Cmovcc64RM #3 v39:usedef k0.0
  Lea64RM v40:def [v18+v39*1+17 x0 f0 m0 c-]
  Cmp64RR v40:use v9:use
  trap-if #7 #28
  Lea64RM v41:def [v7+v39*1+0 x0 f0 m0 c-]
  Movzx32M8 v42:def [v41+v17*1+16 x0 f0 m0 c-]
  return v42:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "arrays off",
      R"text(B0:
  entry #1 #2 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov32RR v14:def v1:use
  Cmp32RR v14:use v13:use
  trap-if #3 #23
  Lea64RM v15:def [v11+v14*4+20 x0 f0 m0 c-]
  Cmp64RR v15:use v9:use
  trap-if #7 #28
  Lea64RM v16:def [v7+v14*4+0 x0 f0 m0 c-]
  Mov32MR [v16+v10*1+16 x0 f0 m0 c-] v1:use
  Test8RR v2:use v2:use
  trap-if #4 #25
  Mov64RR v17:def v2:use
  Shr64RI8 v17:usedef #32
  Mov32RR v18:def v17:use
  Sub32RR v18:usedef v8:use
  Lea64RM v19:def [v18+-*1+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RM v20:def [v7+v17*1+8 x0 f0 m0 c-]
  Mov32RR v21:def v1:use
  Cmp32RR v21:use v20:use
  trap-if #3 #23
  Lea64RM v22:def [v18+v21*1+17 x0 f0 m0 c-]
  Cmp64RR v22:use v9:use
  trap-if #7 #28
  Lea64RM v23:def [v7+v21*1+0 x0 f0 m0 c-]
  Mov8MR [v23+v17*1+16 x0 f0 m0 c-] v1:use
  Test8RR v3:use v3:use
  trap-if #4 #25
  Mov64RR v24:def v3:use
  Shr64RI8 v24:usedef #32
  Mov32RR v25:def v24:use
  Sub32RR v25:usedef v8:use
  Lea64RM v26:def [v25+-*1+16 x0 f0 m0 c-]
  Cmp64RR v26:use v9:use
  trap-if #7 #28
  Mov32RM v27:def [v7+v24*1+8 x0 f0 m0 c-]
  Mov32RR v28:def v1:use
  Cmp32RR v28:use v27:use
  trap-if #3 #23
  Lea64RM v29:def [v25+v28*8+24 x0 f0 m0 c-]
  Cmp64RR v29:use v9:use
  trap-if #7 #28
  Lea64RM v30:def [v7+v28*8+0 x0 f0 m0 c-]
  Mov64MR [v30+v24*1+16 x0 f0 m0 c-] v4:use
  Mov32RR v31:def v1:use
  Cmp32RR v31:use v20:use
  trap-if #3 #23
  Lea64RM v32:def [v18+v31*1+17 x0 f0 m0 c-]
  Cmp64RR v32:use v9:use
  trap-if #7 #28
  Lea64RM v33:def [v7+v31*1+0 x0 f0 m0 c-]
  Movsx32M8 v34:def [v33+v17*1+16 x0 f0 m0 c-]
  Mov32RR v35:def v1:use
  Cmp32RR v35:use v27:use
  trap-if #3 #23
  Lea64RM v36:def [v25+v35*8+24 x0 f0 m0 c-]
  Cmp64RR v36:use v9:use
  trap-if #7 #28
  Lea64RM v37:def [v7+v35*8+0 x0 f0 m0 c-]
  Mov64RM v38:def [v37+v24*1+16 x0 f0 m0 c-]
  Mov32RR v39:def v1:use
  Cmp32RR v39:use v20:use
  trap-if #3 #23
  Lea64RM v40:def [v18+v39*1+17 x0 f0 m0 c-]
  Cmp64RR v40:use v9:use
  trap-if #7 #28
  Lea64RM v41:def [v7+v39*1+0 x0 f0 m0 c-]
  Movzx32M8 v42:def [v41+v17*1+16 x0 f0 m0 c-]
  return v42:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "array copy on",
      R"text(B0:
  entry #1 #1 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v5:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov32RM v7:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RM v8:def [v5+-*1+16 x0 f0 m0 c-]
  Mov64RR v9:def v0:use
  Shr64RI8 v9:usedef #32
  Mov32RR v10:def v9:use
  Sub32RR v10:usedef v7:use
  Lea64RM v11:def [v10+-*1+16 x0 f0 m0 c-]
  Cmp64RR v11:use v8:use
  trap-if #7 #28
  Mov32RM v12:def [v6+v9*1+8 x0 f0 m0 c-]
  Mov64RR v13:def v1:use
  Shr64RI8 v13:usedef #32
  Mov32RR v14:def v13:use
  Sub32RR v14:usedef v7:use
  Lea64RM v15:def [v14+-*1+16 x0 f0 m0 c-]
  Cmp64RR v15:use v8:use
  trap-if #7 #28
  Mov32RM v16:def [v6+v13*1+8 x0 f0 m0 c-]
  Lea64RM v17:def [v10+v12*4+16 x0 f0 m0 c-]
  Cmp64RR v17:use v8:use
  trap-if #7 #28
  Lea64RM v18:def [v14+v16*4+16 x0 f0 m0 c-]
  Cmp64RR v18:use v8:use
  trap-if #7 #28
  Mov32RR v19:def v2:use
  Mov32RR v20:def v2:use
  Mov32RR v21:def v2:use
  Lea64RM v22:def [v19+v21*1+0 x0 f0 m0 c-]
  Cmp64RR v22:use v12:use
  Setcc8R #6 v23:def
  Movzx32R8 v24:def v23:use
  Lea64RM v25:def [v20+v21*1+0 x0 f0 m0 c-]
  Cmp64RR v25:use v16:use
  Setcc8R #6 v26:def
  Movzx32R8 v27:def v26:use
  Lea64RM v28:def [v21+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v28:use #16383
  Setcc8R #6 v29:def
  Movzx32R8 v30:def v29:use
  Mov64RM v31:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v31:use v31:use
  Setcc8R #5 v32:def
  Movzx32R8 v33:def v32:use
  Mov64RM v34:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v35:def [v34+-*1+7 x0 f0 m0 c-]
  Test32RR v35:use v35:use
  Setcc8R #4 v36:def
  Movzx32R8 v37:def v36:use
  And32RR v24:usedef v27:use
  And32RR v24:usedef v30:use
  And32RR v24:usedef v33:use
  And32RR v24:usedef v37:use
  Sub64RR v31:usedef v24:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v31:use
  Mov64RR v38:def v21:use
  Shl64RI8 v38:usedef #2
  Test32RR v24:use v24:use
  Cmovcc64RM #4 v38:usedef k0.0
  Lea64RM v39:def [v9+v19*4+16 x0 f0 m0 c-]
  Lea64RM v40:def [v13+v20*4+16 x0 f0 m0 c-]
  Mov64RR v41:def p0.15:use
  Mov64RR v42:def p0.14:use
  call-stub #29 v41:use v42:use v39:use v40:use v38:use #0 ? v43:def v44:def
  Test64RR v43:use v43:use
  trap-if-pending #5
  branch v24:use L3 L4
B2:
  Mov64RM v57:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v58:def #1
  Test8RR v3:use v3:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v3:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Lea64RM v67:def [v64+v66*1+16 x0 f0 m0 c-]
  Cmp64RR v67:use v62:use
  trap-if #7 #28
  Lea64RM v68:def [v64+v66*1+16 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Mov32RR v69:def v2:use
  Mov64RR v70:def v58:use
  Mov32RR v71:def v2:use
  Lea64RM v72:def [v69+v71*1+0 x0 f0 m0 c-]
  Cmp64RR v72:use v66:use
  Setcc8R #6 v73:def
  Movzx32R8 v74:def v73:use
  Lea64RM v75:def [v70+v71*1+0 x0 f0 m0 c-]
  Cmp64RR v75:use v66:use
  Setcc8R #6 v76:def
  Movzx32R8 v77:def v76:use
  Lea64RM v78:def [v71+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v78:use #65535
  Setcc8R #6 v79:def
  Movzx32R8 v80:def v79:use
  Mov64RM v81:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v81:use v81:use
  Setcc8R #5 v82:def
  Movzx32R8 v83:def v82:use
  Mov64RM v84:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v85:def [v84+-*1+7 x0 f0 m0 c-]
  Test32RR v85:use v85:use
  Setcc8R #4 v86:def
  Movzx32R8 v87:def v86:use
  And32RR v74:usedef v77:use
  And32RR v74:usedef v80:use
  And32RR v74:usedef v83:use
  And32RR v74:usedef v87:use
  Sub64RR v81:usedef v74:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v81:use
  Mov64RR v88:def v71:use
  Test32RR v74:use v74:use
  Cmovcc64RM #4 v88:usedef k0.0
  Lea64RM v89:def [v63+v69*1+16 x0 f0 m0 c-]
  Lea64RM v90:def [v63+v70*1+16 x0 f0 m0 c-]
  Mov64RR v91:def p0.15:use
  Mov64RR v92:def p0.14:use
  call-stub #29 v91:use v92:use v89:use v90:use v88:use #0 ? v93:def v94:def
  Test64RR v93:use v93:use
  trap-if-pending #5
  branch v74:use L6 L7
B3:
  Jmp L2
B4:
  Mov64RM v45:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v46:def v0:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v0:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64MI32 [v45+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v48:def v1:use
  Mov64MR [v45+-*1+32 x0 f0 m0 c-] v48:use
  Mov64RR v49:def v1:use
  Shr64RI8 v49:usedef #32
  Mov64MR [v45+-*1+40 x0 f0 m0 c-] v49:use
  Mov64MI32 [v45+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+48 x0 f0 m0 c-] v2:use
  Mov64MI32 [v45+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+64 x0 f0 m0 c-] v2:use
  Mov32RI v50:def #556
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #27 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L2
B5:
  Mov64RM v107:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v108:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v109:def [v108+-*1+0 x0 f0 m0 c-]
  Mov32RM v110:def [v108+-*1+8 x0 f0 m0 c-]
  Mov64RM v111:def [v108+-*1+16 x0 f0 m0 c-]
  Mov64RR v112:def v0:use
  Shr64RI8 v112:usedef #32
  Mov32RR v113:def v112:use
  Sub32RR v113:usedef v110:use
  Lea64RM v114:def [v113+-*1+16 x0 f0 m0 c-]
  Cmp64RR v114:use v111:use
  trap-if #7 #28
  Mov32RM v115:def [v109+v112*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #10
  return v115:use #0 #0 #0 #0
B6:
  Jmp L5
B7:
  Mov64RM v95:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v96:def v3:use
  Mov64MR [v95+-*1+0 x0 f0 m0 c-] v96:use
  Mov64RR v97:def v3:use
  Shr64RI8 v97:usedef #32
  Mov64MR [v95+-*1+8 x0 f0 m0 c-] v97:use
  Mov64MI32 [v95+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v95+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v95+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v98:def v3:use
  Mov64MR [v95+-*1+32 x0 f0 m0 c-] v98:use
  Mov64RR v99:def v3:use
  Shr64RI8 v99:usedef #32
  Mov64MR [v95+-*1+40 x0 f0 m0 c-] v99:use
  Mov64MI32 [v95+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v95+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v95+-*1+48 x0 f0 m0 c-] v58:use
  Mov64MI32 [v95+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v95+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v95+-*1+64 x0 f0 m0 c-] v2:use
  Mov32RI v100:def #556
  Mov32RI v101:def #1
  Mov32RI v102:def #1
  Mov64RR v103:def p0.15:use
  Mov64RR v104:def p0.14:use
  call-stub #27 v103:use v104:use v100:use v101:use v102:use #0 ? v105:def v106:def
  Test64RR v105:use v105:use
  trap-if-pending #5
  Jmp L5
constants: 0x0
register constants: 0x22c 0x0 0x0 0x1 0x22c 0x1 0x1
)text" },
    { "array copy off",
      R"text(B0:
  entry #1 #1 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v5:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov32RM v7:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RM v8:def [v5+-*1+16 x0 f0 m0 c-]
  Mov64RR v9:def v0:use
  Shr64RI8 v9:usedef #32
  Mov32RR v10:def v9:use
  Sub32RR v10:usedef v7:use
  Lea64RM v11:def [v10+-*1+16 x0 f0 m0 c-]
  Cmp64RR v11:use v8:use
  trap-if #7 #28
  Mov32RM v12:def [v6+v9*1+8 x0 f0 m0 c-]
  Mov64RR v13:def v1:use
  Shr64RI8 v13:usedef #32
  Mov32RR v14:def v13:use
  Sub32RR v14:usedef v7:use
  Lea64RM v15:def [v14+-*1+16 x0 f0 m0 c-]
  Cmp64RR v15:use v8:use
  trap-if #7 #28
  Mov32RM v16:def [v6+v13*1+8 x0 f0 m0 c-]
  Lea64RM v17:def [v10+v12*4+16 x0 f0 m0 c-]
  Cmp64RR v17:use v8:use
  trap-if #7 #28
  Lea64RM v18:def [v14+v16*4+16 x0 f0 m0 c-]
  Cmp64RR v18:use v8:use
  trap-if #7 #28
  Mov32RR v19:def v2:use
  Mov32RR v20:def v2:use
  Mov32RR v21:def v2:use
  Lea64RM v22:def [v19+v21*1+0 x0 f0 m0 c-]
  Cmp64RR v22:use v12:use
  Setcc8R #6 v23:def
  Movzx32R8 v24:def v23:use
  Lea64RM v25:def [v20+v21*1+0 x0 f0 m0 c-]
  Cmp64RR v25:use v16:use
  Setcc8R #6 v26:def
  Movzx32R8 v27:def v26:use
  Lea64RM v28:def [v21+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v28:use #16383
  Setcc8R #6 v29:def
  Movzx32R8 v30:def v29:use
  Mov64RM v31:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v31:use v31:use
  Setcc8R #5 v32:def
  Movzx32R8 v33:def v32:use
  Mov64RM v34:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v35:def [v34+-*1+7 x0 f0 m0 c-]
  Test32RR v35:use v35:use
  Setcc8R #4 v36:def
  Movzx32R8 v37:def v36:use
  And32RR v24:usedef v27:use
  And32RR v24:usedef v30:use
  And32RR v24:usedef v33:use
  And32RR v24:usedef v37:use
  Sub64RR v31:usedef v24:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v31:use
  Mov64RR v38:def v21:use
  Shl64RI8 v38:usedef #2
  Test32RR v24:use v24:use
  Cmovcc64RM #4 v38:usedef k0.0
  Lea64RM v39:def [v9+v19*4+16 x0 f0 m0 c-]
  Lea64RM v40:def [v13+v20*4+16 x0 f0 m0 c-]
  Mov64RR v41:def p0.15:use
  Mov64RR v42:def p0.14:use
  call-stub #29 v41:use v42:use v39:use v40:use v38:use #0 ? v43:def v44:def
  Test64RR v43:use v43:use
  trap-if-pending #5
  branch v24:use L3 L4
B2:
  Mov64RM v57:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v58:def #1
  Test8RR v3:use v3:use
  trap-if #4 #25
  Mov64RM v59:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v60:def [v59+-*1+0 x0 f0 m0 c-]
  Mov32RM v61:def [v59+-*1+8 x0 f0 m0 c-]
  Mov64RM v62:def [v59+-*1+16 x0 f0 m0 c-]
  Mov64RR v63:def v3:use
  Shr64RI8 v63:usedef #32
  Mov32RR v64:def v63:use
  Sub32RR v64:usedef v61:use
  Lea64RM v65:def [v64+-*1+16 x0 f0 m0 c-]
  Cmp64RR v65:use v62:use
  trap-if #7 #28
  Mov32RM v66:def [v60+v63*1+8 x0 f0 m0 c-]
  Lea64RM v67:def [v64+v66*1+16 x0 f0 m0 c-]
  Cmp64RR v67:use v62:use
  trap-if #7 #28
  Lea64RM v68:def [v64+v66*1+16 x0 f0 m0 c-]
  Cmp64RR v68:use v62:use
  trap-if #7 #28
  Mov32RR v69:def v2:use
  Mov64RR v70:def v58:use
  Mov32RR v71:def v2:use
  Lea64RM v72:def [v69+v71*1+0 x0 f0 m0 c-]
  Cmp64RR v72:use v66:use
  Setcc8R #6 v73:def
  Movzx32R8 v74:def v73:use
  Lea64RM v75:def [v70+v71*1+0 x0 f0 m0 c-]
  Cmp64RR v75:use v66:use
  Setcc8R #6 v76:def
  Movzx32R8 v77:def v76:use
  Lea64RM v78:def [v71+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v78:use #65535
  Setcc8R #6 v79:def
  Movzx32R8 v80:def v79:use
  Mov64RM v81:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v81:use v81:use
  Setcc8R #5 v82:def
  Movzx32R8 v83:def v82:use
  Mov64RM v84:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v85:def [v84+-*1+7 x0 f0 m0 c-]
  Test32RR v85:use v85:use
  Setcc8R #4 v86:def
  Movzx32R8 v87:def v86:use
  And32RR v74:usedef v77:use
  And32RR v74:usedef v80:use
  And32RR v74:usedef v83:use
  And32RR v74:usedef v87:use
  Sub64RR v81:usedef v74:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v81:use
  Mov64RR v88:def v71:use
  Test32RR v74:use v74:use
  Cmovcc64RM #4 v88:usedef k0.0
  Lea64RM v89:def [v63+v69*1+16 x0 f0 m0 c-]
  Lea64RM v90:def [v63+v70*1+16 x0 f0 m0 c-]
  Mov64RR v91:def p0.15:use
  Mov64RR v92:def p0.14:use
  call-stub #29 v91:use v92:use v89:use v90:use v88:use #0 ? v93:def v94:def
  Test64RR v93:use v93:use
  trap-if-pending #5
  branch v74:use L6 L7
B3:
  Jmp L2
B4:
  Mov64RM v45:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v46:def v0:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v0:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64MI32 [v45+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v48:def v1:use
  Mov64MR [v45+-*1+32 x0 f0 m0 c-] v48:use
  Mov64RR v49:def v1:use
  Shr64RI8 v49:usedef #32
  Mov64MR [v45+-*1+40 x0 f0 m0 c-] v49:use
  Mov64MI32 [v45+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+48 x0 f0 m0 c-] v2:use
  Mov64MI32 [v45+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+64 x0 f0 m0 c-] v2:use
  Mov32RI v50:def #556
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  call-stub #27 v53:use v54:use v50:use v51:use v52:use #0 ? v55:def v56:def
  Test64RR v55:use v55:use
  trap-if-pending #5
  Jmp L2
B5:
  Mov64RM v107:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v108:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v109:def [v108+-*1+0 x0 f0 m0 c-]
  Mov32RM v110:def [v108+-*1+8 x0 f0 m0 c-]
  Mov64RM v111:def [v108+-*1+16 x0 f0 m0 c-]
  Mov64RR v112:def v0:use
  Shr64RI8 v112:usedef #32
  Mov32RR v113:def v112:use
  Sub32RR v113:usedef v110:use
  Lea64RM v114:def [v113+-*1+16 x0 f0 m0 c-]
  Cmp64RR v114:use v111:use
  trap-if #7 #28
  Mov32RM v115:def [v109+v112*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #10
  return v115:use #0 #0 #0 #0
B6:
  Jmp L5
B7:
  Mov64RM v95:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v96:def v3:use
  Mov64MR [v95+-*1+0 x0 f0 m0 c-] v96:use
  Mov64RR v97:def v3:use
  Shr64RI8 v97:usedef #32
  Mov64MR [v95+-*1+8 x0 f0 m0 c-] v97:use
  Mov64MI32 [v95+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v95+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v95+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v98:def v3:use
  Mov64MR [v95+-*1+32 x0 f0 m0 c-] v98:use
  Mov64RR v99:def v3:use
  Shr64RI8 v99:usedef #32
  Mov64MR [v95+-*1+40 x0 f0 m0 c-] v99:use
  Mov64MI32 [v95+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v95+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v95+-*1+48 x0 f0 m0 c-] v58:use
  Mov64MI32 [v95+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v95+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v95+-*1+64 x0 f0 m0 c-] v2:use
  Mov32RI v100:def #556
  Mov32RI v101:def #1
  Mov32RI v102:def #1
  Mov64RR v103:def p0.15:use
  Mov64RR v104:def p0.14:use
  call-stub #27 v103:use v104:use v100:use v101:use v102:use #0 ? v105:def v106:def
  Test64RR v105:use v105:use
  trap-if-pending #5
  Jmp L5
constants: 0x0
register constants: 0x22c 0x0 0x0 0x1 0x22c 0x1 0x1
)text" },
    { "bulk arrays",
      R"text(B0:
  entry #1 #1 #8
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v5:def v0:use
  Mov64MR [v4+-*1+0 x0 f0 m0 c-] v5:use
  Mov64RR v6:def v0:use
  Shr64RI8 v6:usedef #32
  Mov64MR [v4+-*1+8 x0 f0 m0 c-] v6:use
  Mov64MI32 [v4+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v4+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v4+-*1+16 x0 f0 m0 c-] v1:use
  Mov64MI32 [v4+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v4+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v4+-*1+32 x0 f0 m0 c-] v1:use
  Mov64MI32 [v4+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v4+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v4+-*1+48 x0 f0 m0 c-] v1:use
  Mov32RI v7:def #555
  Mov32RI v8:def #0
  Mov32RI v9:def #0
  Mov64RR v10:def p0.15:use
  Mov64RR v11:def p0.14:use
  call-stub #27 v10:use v11:use v7:use v8:use v9:use #0 ? v12:def v13:def
  Test64RR v12:use v12:use
  trap-if-pending #5
  Mov64RM v14:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v15:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v16:def v0:use
  Mov64MR [v15+-*1+0 x0 f0 m0 c-] v16:use
  Mov64RR v17:def v0:use
  Shr64RI8 v17:usedef #32
  Mov64MR [v15+-*1+8 x0 f0 m0 c-] v17:use
  Mov64MI32 [v15+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v15+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v15+-*1+16 x0 f0 m0 c-] v1:use
  Mov64MI32 [v15+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v15+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v15+-*1+32 x0 f0 m0 c-] v1:use
  Mov64MI32 [v15+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v15+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v15+-*1+48 x0 f0 m0 c-] v1:use
  Mov32RI v18:def #557
  Mov32RI v19:def #0
  Mov32RI v20:def #0
  Mov64RR v21:def p0.15:use
  Mov64RR v22:def p0.14:use
  call-stub #27 v21:use v22:use v18:use v19:use v20:use #0 ? v23:def v24:def
  Test64RR v23:use v23:use
  trap-if-pending #5
  Mov64RM v25:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v26:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v27:def v2:use
  Mov64MR [v26+-*1+0 x0 f0 m0 c-] v27:use
  Mov64RR v28:def v2:use
  Shr64RI8 v28:usedef #32
  Mov64MR [v26+-*1+8 x0 f0 m0 c-] v28:use
  Mov64MI32 [v26+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+16 x0 f0 m0 c-] v1:use
  Mov64MI32 [v26+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+32 x0 f0 m0 c-] v1:use
  Mov64MI32 [v26+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+48 x0 f0 m0 c-] v1:use
  Mov32RI v29:def #558
  Mov32RI v30:def #1
  Mov32RI v31:def #0
  Mov64RR v32:def p0.15:use
  Mov64RR v33:def p0.14:use
  call-stub #27 v32:use v33:use v29:use v30:use v31:use #0 ? v34:def v35:def
  Test64RR v34:use v34:use
  trap-if-pending #5
  Mov64RM v36:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #8
  return #0 #0 #0 #0 #0
constants:
register constants: 0x22b 0x0 0x0 0x22d 0x0 0x0 0x22e 0x1 0x0
)text" },
    { "allocations",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+24 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+24 x0 f0 m0 c-]
  Cmp64RM v5:use [v3+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v8:use #1
  Setcc8R #3 v9:def
  Movzx32R8 v10:def v9:use
  Mov64RM v11:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v12:def [v11+-*1+7 x0 f0 m0 c-]
  Test32RR v12:use v12:use
  Setcc8R #4 v13:def
  Movzx32R8 v14:def v13:use
  And32RR v7:usedef v10:use
  And32RR v7:usedef v14:use
  Mov64RR v15:def v4:use
  Shl64RI8 v15:usedef #32
  Or64RI v15:usedef #1796
  Mov64RR v16:def v8:use
  Sub64RI v16:usedef #1
  Test32RR v7:use v7:use
  Cmovcc64RM #4 v15:usedef k0.0
  Cmovcc64RR #4 v5:usedef v4:use
  Cmovcc64RR #4 v16:usedef v8:use
  Mov64MR [v3+-*1+24 x0 f0 m0 c-] v5:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v16:use
  compare-branch #70 #4 v15:use v15:use L2 L3
B2:
  Mov64RM v26:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v26+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v26+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v26+-*1+16 x0 f0 m0 c-] v1:use
  Mov32RI v27:def #539
  Mov32RI v28:def #0
  Mov32RI v29:def #0
  Mov64RR v30:def p0.15:use
  Mov64RR v31:def p0.14:use
  call-stub #26 v30:use v31:use v27:use v28:use v29:use #0 ? v32:def v33:def
  Test64RR v32:use v32:use
  trap-if-pending #5
  Jmp L4
B3:
  Mov64RM v17:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+0 x0 f0 m0 c-]
  Mov32RM v19:def [v17+-*1+8 x0 f0 m0 c-]
  Mov64RM v20:def [v17+-*1+16 x0 f0 m0 c-]
  Mov64RR v21:def v15:use
  Shr64RI8 v21:usedef #32
  Mov32RR v22:def v21:use
  Sub32RR v22:usedef v19:use
  Lea64RM v23:def [v22+-*1+24 x0 f0 m0 c-]
  Cmp64RR v23:use v20:use
  trap-if #7 #28
  Mov64MR [v18+v21*1+16 x0 f0 m0 c-] v1:use
  Mov32MR [v18+v21*1+8 x0 f0 m0 c-] v0:use
  Mov64RM v24:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v25:def [v24+-*1+0 x0 f0 m0 c-]
  Mov32MR [v18+v21*1+0 x0 f0 m0 c-] v25:use
  Jmp L4
B4:
  Mov64RM v35:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v36:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+24 x0 f0 m0 c-]
  Lea64RM v38:def [v37+-*1+24 x0 f0 m0 c-]
  Cmp64RM v38:use [v36+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v39:def
  Movzx32R8 v40:def v39:use
  Mov64RM v41:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v41:use #1
  Setcc8R #3 v42:def
  Movzx32R8 v43:def v42:use
  Mov64RM v44:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v45:def [v44+-*1+7 x0 f0 m0 c-]
  Test32RR v45:use v45:use
  Setcc8R #4 v46:def
  Movzx32R8 v47:def v46:use
  And32RR v40:usedef v43:use
  And32RR v40:usedef v47:use
  Mov64RR v48:def v37:use
  Shl64RI8 v48:usedef #32
  Or64RI v48:usedef #1796
  Mov64RR v49:def v41:use
  Sub64RI v49:usedef #1
  Test32RR v40:use v40:use
  Cmovcc64RM #4 v48:usedef k0.0
  Cmovcc64RR #4 v38:usedef v37:use
  Cmovcc64RR #4 v49:usedef v41:use
  Mov64MR [v36+-*1+24 x0 f0 m0 c-] v38:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v49:use
  compare-branch #70 #4 v48:use v48:use L5 L6
B5:
  Mov32RI v59:def #540
  Mov32RI v60:def #0
  Mov32RI v61:def #0
  Mov64RR v62:def p0.15:use
  Mov64RR v63:def p0.14:use
  call-stub #26 v62:use v63:use v59:use v60:use v61:use #0 ? v64:def v65:def
  Test64RR v64:use v64:use
  trap-if-pending #5
  Jmp L7
B6:
  Mov64RM v50:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+0 x0 f0 m0 c-]
  Mov32RM v52:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v53:def [v50+-*1+16 x0 f0 m0 c-]
  Mov64RM v54:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v55:def [v54+-*1+0 x0 f0 m0 c-]
  Mov64RR v56:def v48:use
  Shr64RI8 v56:usedef #32
  Mov32RR v57:def v56:use
  Sub32RR v57:usedef v52:use
  Lea64RM v58:def [v57+-*1+4 x0 f0 m0 c-]
  Cmp64RR v58:use v53:use
  trap-if #7 #28
  Mov32MR [v51+v56*1+0 x0 f0 m0 c-] v55:use
  Jmp L7
B7:
  Mov64RM v67:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v68:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v69:def [v68+-*1+24 x0 f0 m0 c-]
  Lea64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Cmp64RM v70:use [v68+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Mov64RM v73:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v73:use #1
  Setcc8R #3 v74:def
  Movzx32R8 v75:def v74:use
  Mov64RM v76:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v77:def [v76+-*1+7 x0 f0 m0 c-]
  Test32RR v77:use v77:use
  Setcc8R #4 v78:def
  Movzx32R8 v79:def v78:use
  And32RR v72:usedef v75:use
  And32RR v72:usedef v79:use
  Mov64RR v80:def v69:use
  Shl64RI8 v80:usedef #32
  Or64RI v80:usedef #1796
  Mov64RR v81:def v73:use
  Sub64RI v81:usedef #1
  Test32RR v72:use v72:use
  Cmovcc64RM #4 v80:usedef k0.0
  Cmovcc64RR #4 v70:usedef v69:use
  Cmovcc64RR #4 v81:usedef v73:use
  Mov64MR [v68+-*1+24 x0 f0 m0 c-] v70:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v81:use
  compare-branch #70 #4 v80:use v80:use L8 L9
B8:
  Mov32RI v91:def #540
  Mov32RI v92:def #1
  Mov32RI v93:def #0
  Mov64RR v94:def p0.15:use
  Mov64RR v95:def p0.14:use
  call-stub #26 v94:use v95:use v91:use v92:use v93:use #0 ? v96:def v97:def
  Test64RR v96:use v96:use
  trap-if-pending #5
  Jmp L10
B9:
  Mov64RM v82:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v83:def [v82+-*1+0 x0 f0 m0 c-]
  Mov32RM v84:def [v82+-*1+8 x0 f0 m0 c-]
  Mov64RM v85:def [v82+-*1+16 x0 f0 m0 c-]
  Mov64RM v86:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v87:def [v86+-*1+4 x0 f0 m0 c-]
  Mov64RR v88:def v80:use
  Shr64RI8 v88:usedef #32
  Mov32RR v89:def v88:use
  Sub32RR v89:usedef v84:use
  Lea64RM v90:def [v89+-*1+4 x0 f0 m0 c-]
  Cmp64RR v90:use v85:use
  trap-if #7 #28
  Mov32MR [v83+v88*1+0 x0 f0 m0 c-] v87:use
  Jmp L10
B10:
  Mov64RM v99:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v100:def v0:use
  Mov64RR v101:def v100:use
  Shl64RI8 v101:usedef #2
  Lea64RM v102:def [v101+-*1+23 x0 f0 m0 c-]
  Mov64RR v103:def v102:use
  And64RI8 v103:usedef #-8
  Mov32RI v104:def #65544
  Mov64RR v105:def v103:use
  Mov64RR v106:def v104:use
  Cmp32RI8 v0:use #64
  Cmovcc64RR #7 v105:usedef v106:use
  Mov64RM v107:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v108:def [v107+-*1+24 x0 f0 m0 c-]
  Mov64RR v109:def v108:use
  Add64RR v109:usedef v105:use
  Mov64RR v110:def v105:use
  Add64RI v110:usedef #63
  Shr64RI8 v110:usedef #6
  Cmp64RM v109:use [v107+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v111:def
  Movzx32R8 v112:def v111:use
  Mov64RM v113:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v113:use v110:use
  Setcc8R #3 v114:def
  Movzx32R8 v115:def v114:use
  Mov64RM v116:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v117:def [v116+-*1+7 x0 f0 m0 c-]
  Test32RR v117:use v117:use
  Setcc8R #4 v118:def
  Movzx32R8 v119:def v118:use
  And32RR v112:usedef v115:use
  And32RR v112:usedef v119:use
  Mov64RR v120:def v108:use
  Shl64RI8 v120:usedef #32
  Or64RI v120:usedef #1797
  Mov64RR v121:def v113:use
  Sub64RR v121:usedef v110:use
  Test32RR v112:use v112:use
  Cmovcc64RM #4 v120:usedef k0.0
  Cmovcc64RR #4 v109:usedef v108:use
  Cmovcc64RR #4 v121:usedef v113:use
  Mov64MR [v107+-*1+24 x0 f0 m0 c-] v109:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v121:use
  compare-branch #70 #4 v120:use v120:use L11 L12
B11:
  Mov64RM v146:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v146+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v146+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v147:def #545
  Mov32RI v148:def #2
  Mov32RI v149:def #0
  Mov64RR v150:def p0.15:use
  Mov64RR v151:def p0.14:use
  call-stub #26 v150:use v151:use v147:use v148:use v149:use #0 ? v152:def v153:def
  Test64RR v152:use v152:use
  trap-if-pending #5
  Jmp L16
B12:
  Mov64RM v122:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v123:def [v122+-*1+0 x0 f0 m0 c-]
  Mov32RM v124:def [v122+-*1+8 x0 f0 m0 c-]
  Mov64RM v125:def [v122+-*1+16 x0 f0 m0 c-]
  Mov64RM v126:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v127:def [v126+-*1+8 x0 f0 m0 c-]
  Mov64RR v128:def v120:use
  Shr64RI8 v128:usedef #32
  Mov32RR v129:def v128:use
  Sub32RR v129:usedef v124:use
  Lea64RM v130:def [v129+-*1+4 x0 f0 m0 c-]
  Cmp64RR v130:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+0 x0 f0 m0 c-] v127:use
  Lea64RM v131:def [v129+-*1+12 x0 f0 m0 c-]
  Cmp64RR v131:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+8 x0 f0 m0 c-] v0:use
  Mov32RI v132:def #0
  Jmp L13
B13:
  compare-branch #57 #2 v133:use v0:use L14 L15
B14:
  Mov64RM v134:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v135:def [v134+-*1+0 x0 f0 m0 c-]
  Mov32RM v136:def [v134+-*1+8 x0 f0 m0 c-]
  Mov64RM v137:def [v134+-*1+16 x0 f0 m0 c-]
  Mov64RR v138:def v120:use
  Shr64RI8 v138:usedef #32
  Mov32RR v139:def v138:use
  Sub32RR v139:usedef v136:use
  Lea64RM v140:def [v139+-*1+16 x0 f0 m0 c-]
  Cmp64RR v140:use v137:use
  trap-if #7 #28
  Mov32RM v141:def [v135+v138*1+8 x0 f0 m0 c-]
  Mov32RR v142:def v133:use
  Cmp32RR v142:use v141:use
  trap-if #3 #23
  Cmovcc64RM #3 v142:usedef k0.0
  Lea64RM v143:def [v139+v142*4+20 x0 f0 m0 c-]
  Cmp64RR v143:use v137:use
  trap-if #7 #28
  Lea64RM v144:def [v135+v142*4+0 x0 f0 m0 c-]
  Mov32MR [v144+v138*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v145:def [v133+-*1+1 x0 f0 m0 c-]
  Jmp L13
B15:
  Jmp L16
B16:
  Mov64RM v155:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v156:def v0:use
  Mov64RR v157:def v156:use
  Shl64RI8 v157:usedef #2
  Lea64RM v158:def [v157+-*1+23 x0 f0 m0 c-]
  Mov64RR v159:def v158:use
  And64RI8 v159:usedef #-8
  Mov64RM v160:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v161:def [v160+-*1+24 x0 f0 m0 c-]
  Mov64RR v162:def v161:use
  Add64RR v162:usedef v159:use
  Mov64RR v163:def v159:use
  Add64RI v163:usedef #63
  Shr64RI8 v163:usedef #6
  Cmp64RM v162:use [v160+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v164:def
  Movzx32R8 v165:def v164:use
  Mov64RM v166:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v166:use v163:use
  Setcc8R #3 v167:def
  Movzx32R8 v168:def v167:use
  Mov64RM v169:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v170:def [v169+-*1+7 x0 f0 m0 c-]
  Test32RR v170:use v170:use
  Setcc8R #4 v171:def
  Movzx32R8 v172:def v171:use
  And32RR v165:usedef v168:use
  And32RR v165:usedef v172:use
  Mov64RR v173:def v161:use
  Shl64RI8 v173:usedef #32
  Or64RI v173:usedef #1797
  Mov64RR v174:def v166:use
  Sub64RR v174:usedef v163:use
  Test32RR v165:use v165:use
  Cmovcc64RM #4 v173:usedef k0.0
  Cmovcc64RR #4 v162:usedef v161:use
  Cmovcc64RR #4 v174:usedef v166:use
  Mov64MR [v160+-*1+24 x0 f0 m0 c-] v162:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v174:use
  compare-branch #70 #4 v173:use v173:use L17 L18
B17:
  Mov64RM v185:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v185+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v185+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v185+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v186:def #546
  Mov32RI v187:def #2
  Mov32RI v188:def #0
  Mov64RR v189:def p0.15:use
  Mov64RR v190:def p0.14:use
  call-stub #26 v189:use v190:use v186:use v187:use v188:use #0 ? v191:def v192:def
  Test64RR v191:use v191:use
  trap-if-pending #5
  Jmp L19
B18:
  Mov64RM v175:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v176:def [v175+-*1+0 x0 f0 m0 c-]
  Mov32RM v177:def [v175+-*1+8 x0 f0 m0 c-]
  Mov64RM v178:def [v175+-*1+16 x0 f0 m0 c-]
  Mov64RM v179:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v180:def [v179+-*1+8 x0 f0 m0 c-]
  Mov64RR v181:def v173:use
  Shr64RI8 v181:usedef #32
  Mov32RR v182:def v181:use
  Sub32RR v182:usedef v177:use
  Lea64RM v183:def [v182+-*1+4 x0 f0 m0 c-]
  Cmp64RR v183:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+0 x0 f0 m0 c-] v180:use
  Lea64RM v184:def [v182+-*1+12 x0 f0 m0 c-]
  Cmp64RR v184:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+8 x0 f0 m0 c-] v0:use
  Jmp L19
B19:
  Mov64RM v194:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v195:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v196:def [v195+-*1+24 x0 f0 m0 c-]
  Lea64RM v197:def [v196+-*1+32 x0 f0 m0 c-]
  Cmp64RM v197:use [v195+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v198:def
  Movzx32R8 v199:def v198:use
  Mov64RM v200:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v200:use #1
  Setcc8R #3 v201:def
  Movzx32R8 v202:def v201:use
  Mov64RM v203:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v204:def [v203+-*1+7 x0 f0 m0 c-]
  Test32RR v204:use v204:use
  Setcc8R #4 v205:def
  Movzx32R8 v206:def v205:use
  And32RR v199:usedef v202:use
  And32RR v199:usedef v206:use
  Mov64RR v207:def v196:use
  Shl64RI8 v207:usedef #32
  Or64RI v207:usedef #1797
  Mov64RR v208:def v200:use
  Sub64RI v208:usedef #1
  Test32RR v199:use v199:use
  Cmovcc64RM #4 v207:usedef k0.0
  Cmovcc64RR #4 v197:usedef v196:use
  Cmovcc64RR #4 v208:usedef v200:use
  Mov64MR [v195+-*1+24 x0 f0 m0 c-] v197:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v208:use
  compare-branch #70 #4 v207:use v207:use L20 L21
B20:
  Mov64RM v223:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v223+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+32 x0 f0 m0 c-] v0:use
  Mov32RI v224:def #547
  Mov32RI v225:def #2
  Mov32RI v226:def #3
  Mov64RR v227:def p0.15:use
  Mov64RR v228:def p0.14:use
  call-stub #26 v227:use v228:use v224:use v225:use v226:use #0 ? v229:def v230:def
  Test64RR v229:use v229:use
  trap-if-pending #5
  Jmp L22
B21:
  Mov64RM v209:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v210:def [v209+-*1+0 x0 f0 m0 c-]
  Mov32RM v211:def [v209+-*1+8 x0 f0 m0 c-]
  Mov64RM v212:def [v209+-*1+16 x0 f0 m0 c-]
  Mov64RM v213:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v214:def [v213+-*1+8 x0 f0 m0 c-]
  Mov64RR v215:def v207:use
  Shr64RI8 v215:usedef #32
  Mov32RR v216:def v215:use
  Sub32RR v216:usedef v211:use
  Lea64RM v217:def [v216+-*1+4 x0 f0 m0 c-]
  Cmp64RR v217:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+0 x0 f0 m0 c-] v214:use
  Mov32RI v218:def #3
  Lea64RM v219:def [v216+-*1+12 x0 f0 m0 c-]
  Cmp64RR v219:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+8 x0 f0 m0 c-] v218:use
  Lea64RM v220:def [v216+-*1+20 x0 f0 m0 c-]
  Cmp64RR v220:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+16 x0 f0 m0 c-] v0:use
  Lea64RM v221:def [v216+-*1+24 x0 f0 m0 c-]
  Cmp64RR v221:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+20 x0 f0 m0 c-] v0:use
  Lea64RM v222:def [v216+-*1+28 x0 f0 m0 c-]
  Cmp64RR v222:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+24 x0 f0 m0 c-] v0:use
  Jmp L22
B22:
  Mov64RM v232:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v233:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v233+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v233+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v234:def #548
  Mov32RI v235:def #2
)text" R"text(  Mov32RI v236:def #0
  Mov64RR v237:def p0.15:use
  Mov64RR v238:def p0.14:use
  call-stub #26 v237:use v238:use v234:use v235:use v236:use #0 ? v239:def v240:def
  Test64RR v239:use v239:use
  trap-if-pending #5
  Mov64RM v241:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v242:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v243:def [v242+-*1+24 x0 f0 m0 c-]
  Lea64RM v244:def [v243+-*1+24 x0 f0 m0 c-]
  Cmp64RM v244:use [v242+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v245:def
  Movzx32R8 v246:def v245:use
  Mov64RM v247:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v247:use #1
  Setcc8R #3 v248:def
  Movzx32R8 v249:def v248:use
  Mov64RM v250:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v251:def [v250+-*1+7 x0 f0 m0 c-]
  Test32RR v251:use v251:use
  Setcc8R #4 v252:def
  Movzx32R8 v253:def v252:use
  And32RR v246:usedef v249:use
  And32RR v246:usedef v253:use
  Mov64RR v254:def v243:use
  Shl64RI8 v254:usedef #32
  Or64RI v254:usedef #1796
  Mov64RR v255:def v247:use
  Sub64RI v255:usedef #1
  Test32RR v246:use v246:use
  Cmovcc64RM #4 v254:usedef k0.0
  Cmovcc64RR #4 v244:usedef v243:use
  Cmovcc64RR #4 v255:usedef v247:use
  Mov64MR [v242+-*1+24 x0 f0 m0 c-] v244:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v255:use
  compare-branch #70 #4 v254:use v254:use L23 L24
B23:
  Mov32RI v265:def #540
  Mov32RI v266:def #0
  Mov32RI v267:def #0
  Mov64RR v268:def p0.15:use
  Mov64RR v269:def p0.14:use
  call-stub #26 v268:use v269:use v265:use v266:use v267:use #0 ? v270:def v271:def
  Test64RR v270:use v270:use
  trap-if-pending #5
  Jmp L25
B24:
  Mov64RM v256:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v257:def [v256+-*1+0 x0 f0 m0 c-]
  Mov32RM v258:def [v256+-*1+8 x0 f0 m0 c-]
  Mov64RM v259:def [v256+-*1+16 x0 f0 m0 c-]
  Mov64RM v260:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v261:def [v260+-*1+0 x0 f0 m0 c-]
  Mov64RR v262:def v254:use
  Shr64RI8 v262:usedef #32
  Mov32RR v263:def v262:use
  Sub32RR v263:usedef v258:use
  Lea64RM v264:def [v263+-*1+4 x0 f0 m0 c-]
  Cmp64RR v264:use v259:use
  trap-if #7 #28
  Mov32MR [v257+v262*1+0 x0 f0 m0 c-] v261:use
  Jmp L25
B25:
  Mov64RM v273:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v272:use #0 #0 #0 #0
constants: 0x0
register constants: 0x21b 0x0 0x0 0x21c 0x0 0x0 0x21c 0x1 0x0 0x10008 0x0 0x221 0x2 0x0 0x222 0x2 0x0 0x3 0x223 0x2 0x3 0x224 0x2 0x0 0x21c 0x0 0x0
)text" },
    { "allocations array",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+24 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+24 x0 f0 m0 c-]
  Cmp64RM v5:use [v3+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v8:use #1
  Setcc8R #3 v9:def
  Movzx32R8 v10:def v9:use
  Mov64RM v11:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v12:def [v11+-*1+7 x0 f0 m0 c-]
  Test32RR v12:use v12:use
  Setcc8R #4 v13:def
  Movzx32R8 v14:def v13:use
  And32RR v7:usedef v10:use
  And32RR v7:usedef v14:use
  Mov64RR v15:def v4:use
  Shl64RI8 v15:usedef #32
  Or64RI v15:usedef #1796
  Mov64RR v16:def v8:use
  Sub64RI v16:usedef #1
  Test32RR v7:use v7:use
  Cmovcc64RM #4 v15:usedef k0.0
  Cmovcc64RR #4 v5:usedef v4:use
  Cmovcc64RR #4 v16:usedef v8:use
  Mov64MR [v3+-*1+24 x0 f0 m0 c-] v5:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v16:use
  compare-branch #70 #4 v15:use v15:use L2 L3
B2:
  Mov64RM v26:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v26+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v26+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v26+-*1+16 x0 f0 m0 c-] v1:use
  Mov32RI v27:def #539
  Mov32RI v28:def #0
  Mov32RI v29:def #0
  Mov64RR v30:def p0.15:use
  Mov64RR v31:def p0.14:use
  call-stub #26 v30:use v31:use v27:use v28:use v29:use #0 ? v32:def v33:def
  Test64RR v32:use v32:use
  trap-if-pending #5
  Jmp L4
B3:
  Mov64RM v17:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+0 x0 f0 m0 c-]
  Mov32RM v19:def [v17+-*1+8 x0 f0 m0 c-]
  Mov64RM v20:def [v17+-*1+16 x0 f0 m0 c-]
  Mov64RR v21:def v15:use
  Shr64RI8 v21:usedef #32
  Mov32RR v22:def v21:use
  Sub32RR v22:usedef v19:use
  Lea64RM v23:def [v22+-*1+24 x0 f0 m0 c-]
  Cmp64RR v23:use v20:use
  trap-if #7 #28
  Mov64MR [v18+v21*1+16 x0 f0 m0 c-] v1:use
  Mov32MR [v18+v21*1+8 x0 f0 m0 c-] v0:use
  Mov64RM v24:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v25:def [v24+-*1+0 x0 f0 m0 c-]
  Mov32MR [v18+v21*1+0 x0 f0 m0 c-] v25:use
  Jmp L4
B4:
  Mov64RM v35:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v36:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+24 x0 f0 m0 c-]
  Lea64RM v38:def [v37+-*1+24 x0 f0 m0 c-]
  Cmp64RM v38:use [v36+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v39:def
  Movzx32R8 v40:def v39:use
  Mov64RM v41:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v41:use #1
  Setcc8R #3 v42:def
  Movzx32R8 v43:def v42:use
  Mov64RM v44:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v45:def [v44+-*1+7 x0 f0 m0 c-]
  Test32RR v45:use v45:use
  Setcc8R #4 v46:def
  Movzx32R8 v47:def v46:use
  And32RR v40:usedef v43:use
  And32RR v40:usedef v47:use
  Mov64RR v48:def v37:use
  Shl64RI8 v48:usedef #32
  Or64RI v48:usedef #1796
  Mov64RR v49:def v41:use
  Sub64RI v49:usedef #1
  Test32RR v40:use v40:use
  Cmovcc64RM #4 v48:usedef k0.0
  Cmovcc64RR #4 v38:usedef v37:use
  Cmovcc64RR #4 v49:usedef v41:use
  Mov64MR [v36+-*1+24 x0 f0 m0 c-] v38:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v49:use
  compare-branch #70 #4 v48:use v48:use L5 L6
B5:
  Mov32RI v59:def #540
  Mov32RI v60:def #0
  Mov32RI v61:def #0
  Mov64RR v62:def p0.15:use
  Mov64RR v63:def p0.14:use
  call-stub #26 v62:use v63:use v59:use v60:use v61:use #0 ? v64:def v65:def
  Test64RR v64:use v64:use
  trap-if-pending #5
  Jmp L7
B6:
  Mov64RM v50:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+0 x0 f0 m0 c-]
  Mov32RM v52:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v53:def [v50+-*1+16 x0 f0 m0 c-]
  Mov64RM v54:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v55:def [v54+-*1+0 x0 f0 m0 c-]
  Mov64RR v56:def v48:use
  Shr64RI8 v56:usedef #32
  Mov32RR v57:def v56:use
  Sub32RR v57:usedef v52:use
  Lea64RM v58:def [v57+-*1+4 x0 f0 m0 c-]
  Cmp64RR v58:use v53:use
  trap-if #7 #28
  Mov32MR [v51+v56*1+0 x0 f0 m0 c-] v55:use
  Jmp L7
B7:
  Mov64RM v67:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v68:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v69:def [v68+-*1+24 x0 f0 m0 c-]
  Lea64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Cmp64RM v70:use [v68+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Mov64RM v73:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v73:use #1
  Setcc8R #3 v74:def
  Movzx32R8 v75:def v74:use
  Mov64RM v76:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v77:def [v76+-*1+7 x0 f0 m0 c-]
  Test32RR v77:use v77:use
  Setcc8R #4 v78:def
  Movzx32R8 v79:def v78:use
  And32RR v72:usedef v75:use
  And32RR v72:usedef v79:use
  Mov64RR v80:def v69:use
  Shl64RI8 v80:usedef #32
  Or64RI v80:usedef #1796
  Mov64RR v81:def v73:use
  Sub64RI v81:usedef #1
  Test32RR v72:use v72:use
  Cmovcc64RM #4 v80:usedef k0.0
  Cmovcc64RR #4 v70:usedef v69:use
  Cmovcc64RR #4 v81:usedef v73:use
  Mov64MR [v68+-*1+24 x0 f0 m0 c-] v70:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v81:use
  compare-branch #70 #4 v80:use v80:use L8 L9
B8:
  Mov32RI v91:def #540
  Mov32RI v92:def #1
  Mov32RI v93:def #0
  Mov64RR v94:def p0.15:use
  Mov64RR v95:def p0.14:use
  call-stub #26 v94:use v95:use v91:use v92:use v93:use #0 ? v96:def v97:def
  Test64RR v96:use v96:use
  trap-if-pending #5
  Jmp L10
B9:
  Mov64RM v82:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v83:def [v82+-*1+0 x0 f0 m0 c-]
  Mov32RM v84:def [v82+-*1+8 x0 f0 m0 c-]
  Mov64RM v85:def [v82+-*1+16 x0 f0 m0 c-]
  Mov64RM v86:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v87:def [v86+-*1+4 x0 f0 m0 c-]
  Mov64RR v88:def v80:use
  Shr64RI8 v88:usedef #32
  Mov32RR v89:def v88:use
  Sub32RR v89:usedef v84:use
  Lea64RM v90:def [v89+-*1+4 x0 f0 m0 c-]
  Cmp64RR v90:use v85:use
  trap-if #7 #28
  Mov32MR [v83+v88*1+0 x0 f0 m0 c-] v87:use
  Jmp L10
B10:
  Mov64RM v99:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v100:def v0:use
  Mov64RR v101:def v100:use
  Shl64RI8 v101:usedef #2
  Lea64RM v102:def [v101+-*1+23 x0 f0 m0 c-]
  Mov64RR v103:def v102:use
  And64RI8 v103:usedef #-8
  Mov32RI v104:def #65544
  Mov64RR v105:def v103:use
  Mov64RR v106:def v104:use
  Cmp32RI8 v0:use #64
  Cmovcc64RR #7 v105:usedef v106:use
  Mov64RM v107:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v108:def [v107+-*1+24 x0 f0 m0 c-]
  Mov64RR v109:def v108:use
  Add64RR v109:usedef v105:use
  Mov64RR v110:def v105:use
  Add64RI v110:usedef #63
  Shr64RI8 v110:usedef #6
  Cmp64RM v109:use [v107+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v111:def
  Movzx32R8 v112:def v111:use
  Mov64RM v113:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v113:use v110:use
  Setcc8R #3 v114:def
  Movzx32R8 v115:def v114:use
  Mov64RM v116:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v117:def [v116+-*1+7 x0 f0 m0 c-]
  Test32RR v117:use v117:use
  Setcc8R #4 v118:def
  Movzx32R8 v119:def v118:use
  And32RR v112:usedef v115:use
  And32RR v112:usedef v119:use
  Mov64RR v120:def v108:use
  Shl64RI8 v120:usedef #32
  Or64RI v120:usedef #1797
  Mov64RR v121:def v113:use
  Sub64RR v121:usedef v110:use
  Test32RR v112:use v112:use
  Cmovcc64RM #4 v120:usedef k0.0
  Cmovcc64RR #4 v109:usedef v108:use
  Cmovcc64RR #4 v121:usedef v113:use
  Mov64MR [v107+-*1+24 x0 f0 m0 c-] v109:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v121:use
  compare-branch #70 #4 v120:use v120:use L11 L12
B11:
  Mov64RM v146:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v146+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v146+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v147:def #545
  Mov32RI v148:def #2
  Mov32RI v149:def #0
  Mov64RR v150:def p0.15:use
  Mov64RR v151:def p0.14:use
  call-stub #26 v150:use v151:use v147:use v148:use v149:use #0 ? v152:def v153:def
  Test64RR v152:use v152:use
  trap-if-pending #5
  Jmp L16
B12:
  Mov64RM v122:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v123:def [v122+-*1+0 x0 f0 m0 c-]
  Mov32RM v124:def [v122+-*1+8 x0 f0 m0 c-]
  Mov64RM v125:def [v122+-*1+16 x0 f0 m0 c-]
  Mov64RM v126:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v127:def [v126+-*1+8 x0 f0 m0 c-]
  Mov64RR v128:def v120:use
  Shr64RI8 v128:usedef #32
  Mov32RR v129:def v128:use
  Sub32RR v129:usedef v124:use
  Lea64RM v130:def [v129+-*1+4 x0 f0 m0 c-]
  Cmp64RR v130:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+0 x0 f0 m0 c-] v127:use
  Lea64RM v131:def [v129+-*1+12 x0 f0 m0 c-]
  Cmp64RR v131:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+8 x0 f0 m0 c-] v0:use
  Mov32RI v132:def #0
  Jmp L13
B13:
  compare-branch #57 #2 v133:use v0:use L14 L15
B14:
  Mov64RM v134:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v135:def [v134+-*1+0 x0 f0 m0 c-]
  Mov32RM v136:def [v134+-*1+8 x0 f0 m0 c-]
  Mov64RM v137:def [v134+-*1+16 x0 f0 m0 c-]
  Mov64RR v138:def v120:use
  Shr64RI8 v138:usedef #32
  Mov32RR v139:def v138:use
  Sub32RR v139:usedef v136:use
  Lea64RM v140:def [v139+-*1+16 x0 f0 m0 c-]
  Cmp64RR v140:use v137:use
  trap-if #7 #28
  Mov32RM v141:def [v135+v138*1+8 x0 f0 m0 c-]
  Mov32RR v142:def v133:use
  Cmp32RR v142:use v141:use
  trap-if #3 #23
  Cmovcc64RM #3 v142:usedef k0.0
  Lea64RM v143:def [v139+v142*4+20 x0 f0 m0 c-]
  Cmp64RR v143:use v137:use
  trap-if #7 #28
  Lea64RM v144:def [v135+v142*4+0 x0 f0 m0 c-]
  Mov32MR [v144+v138*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v145:def [v133+-*1+1 x0 f0 m0 c-]
  Jmp L13
B15:
  Jmp L16
B16:
  Mov64RM v155:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v156:def v0:use
  Mov64RR v157:def v156:use
  Shl64RI8 v157:usedef #2
  Lea64RM v158:def [v157+-*1+23 x0 f0 m0 c-]
  Mov64RR v159:def v158:use
  And64RI8 v159:usedef #-8
  Mov64RM v160:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v161:def [v160+-*1+24 x0 f0 m0 c-]
  Mov64RR v162:def v161:use
  Add64RR v162:usedef v159:use
  Mov64RR v163:def v159:use
  Add64RI v163:usedef #63
  Shr64RI8 v163:usedef #6
  Cmp64RM v162:use [v160+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v164:def
  Movzx32R8 v165:def v164:use
  Mov64RM v166:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v166:use v163:use
  Setcc8R #3 v167:def
  Movzx32R8 v168:def v167:use
  Mov64RM v169:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v170:def [v169+-*1+7 x0 f0 m0 c-]
  Test32RR v170:use v170:use
  Setcc8R #4 v171:def
  Movzx32R8 v172:def v171:use
  And32RR v165:usedef v168:use
  And32RR v165:usedef v172:use
  Mov64RR v173:def v161:use
  Shl64RI8 v173:usedef #32
  Or64RI v173:usedef #1797
  Mov64RR v174:def v166:use
  Sub64RR v174:usedef v163:use
  Test32RR v165:use v165:use
  Cmovcc64RM #4 v173:usedef k0.0
  Cmovcc64RR #4 v162:usedef v161:use
  Cmovcc64RR #4 v174:usedef v166:use
  Mov64MR [v160+-*1+24 x0 f0 m0 c-] v162:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v174:use
  compare-branch #70 #4 v173:use v173:use L17 L18
B17:
  Mov64RM v185:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v185+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v185+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v185+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v186:def #546
  Mov32RI v187:def #2
  Mov32RI v188:def #0
  Mov64RR v189:def p0.15:use
  Mov64RR v190:def p0.14:use
  call-stub #26 v189:use v190:use v186:use v187:use v188:use #0 ? v191:def v192:def
  Test64RR v191:use v191:use
  trap-if-pending #5
  Jmp L19
B18:
  Mov64RM v175:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v176:def [v175+-*1+0 x0 f0 m0 c-]
  Mov32RM v177:def [v175+-*1+8 x0 f0 m0 c-]
  Mov64RM v178:def [v175+-*1+16 x0 f0 m0 c-]
  Mov64RM v179:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v180:def [v179+-*1+8 x0 f0 m0 c-]
  Mov64RR v181:def v173:use
  Shr64RI8 v181:usedef #32
  Mov32RR v182:def v181:use
  Sub32RR v182:usedef v177:use
  Lea64RM v183:def [v182+-*1+4 x0 f0 m0 c-]
  Cmp64RR v183:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+0 x0 f0 m0 c-] v180:use
  Lea64RM v184:def [v182+-*1+12 x0 f0 m0 c-]
  Cmp64RR v184:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+8 x0 f0 m0 c-] v0:use
  Jmp L19
B19:
  Mov64RM v194:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v195:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v196:def [v195+-*1+24 x0 f0 m0 c-]
  Lea64RM v197:def [v196+-*1+32 x0 f0 m0 c-]
  Cmp64RM v197:use [v195+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v198:def
  Movzx32R8 v199:def v198:use
  Mov64RM v200:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v200:use #1
  Setcc8R #3 v201:def
  Movzx32R8 v202:def v201:use
  Mov64RM v203:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v204:def [v203+-*1+7 x0 f0 m0 c-]
  Test32RR v204:use v204:use
  Setcc8R #4 v205:def
  Movzx32R8 v206:def v205:use
  And32RR v199:usedef v202:use
  And32RR v199:usedef v206:use
  Mov64RR v207:def v196:use
  Shl64RI8 v207:usedef #32
  Or64RI v207:usedef #1797
  Mov64RR v208:def v200:use
  Sub64RI v208:usedef #1
  Test32RR v199:use v199:use
  Cmovcc64RM #4 v207:usedef k0.0
  Cmovcc64RR #4 v197:usedef v196:use
  Cmovcc64RR #4 v208:usedef v200:use
  Mov64MR [v195+-*1+24 x0 f0 m0 c-] v197:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v208:use
  compare-branch #70 #4 v207:use v207:use L20 L21
B20:
  Mov64RM v223:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v223+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+32 x0 f0 m0 c-] v0:use
  Mov32RI v224:def #547
  Mov32RI v225:def #2
  Mov32RI v226:def #3
  Mov64RR v227:def p0.15:use
  Mov64RR v228:def p0.14:use
  call-stub #26 v227:use v228:use v224:use v225:use v226:use #0 ? v229:def v230:def
  Test64RR v229:use v229:use
  trap-if-pending #5
  Jmp L22
B21:
  Mov64RM v209:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v210:def [v209+-*1+0 x0 f0 m0 c-]
  Mov32RM v211:def [v209+-*1+8 x0 f0 m0 c-]
  Mov64RM v212:def [v209+-*1+16 x0 f0 m0 c-]
  Mov64RM v213:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v214:def [v213+-*1+8 x0 f0 m0 c-]
  Mov64RR v215:def v207:use
  Shr64RI8 v215:usedef #32
  Mov32RR v216:def v215:use
  Sub32RR v216:usedef v211:use
  Lea64RM v217:def [v216+-*1+4 x0 f0 m0 c-]
  Cmp64RR v217:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+0 x0 f0 m0 c-] v214:use
  Mov32RI v218:def #3
  Lea64RM v219:def [v216+-*1+12 x0 f0 m0 c-]
  Cmp64RR v219:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+8 x0 f0 m0 c-] v218:use
  Lea64RM v220:def [v216+-*1+20 x0 f0 m0 c-]
  Cmp64RR v220:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+16 x0 f0 m0 c-] v0:use
  Lea64RM v221:def [v216+-*1+24 x0 f0 m0 c-]
  Cmp64RR v221:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+20 x0 f0 m0 c-] v0:use
  Lea64RM v222:def [v216+-*1+28 x0 f0 m0 c-]
  Cmp64RR v222:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+24 x0 f0 m0 c-] v0:use
  Jmp L22
B22:
  Mov64RM v232:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v233:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v233+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v233+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v234:def #548
  Mov32RI v235:def #2
)text" R"text(  Mov32RI v236:def #0
  Mov64RR v237:def p0.15:use
  Mov64RR v238:def p0.14:use
  call-stub #26 v237:use v238:use v234:use v235:use v236:use #0 ? v239:def v240:def
  Test64RR v239:use v239:use
  trap-if-pending #5
  Mov64RM v241:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v242:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v243:def [v242+-*1+24 x0 f0 m0 c-]
  Lea64RM v244:def [v243+-*1+24 x0 f0 m0 c-]
  Cmp64RM v244:use [v242+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v245:def
  Movzx32R8 v246:def v245:use
  Mov64RM v247:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v247:use #1
  Setcc8R #3 v248:def
  Movzx32R8 v249:def v248:use
  Mov64RM v250:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v251:def [v250+-*1+7 x0 f0 m0 c-]
  Test32RR v251:use v251:use
  Setcc8R #4 v252:def
  Movzx32R8 v253:def v252:use
  And32RR v246:usedef v249:use
  And32RR v246:usedef v253:use
  Mov64RR v254:def v243:use
  Shl64RI8 v254:usedef #32
  Or64RI v254:usedef #1796
  Mov64RR v255:def v247:use
  Sub64RI v255:usedef #1
  Test32RR v246:use v246:use
  Cmovcc64RM #4 v254:usedef k0.0
  Cmovcc64RR #4 v244:usedef v243:use
  Cmovcc64RR #4 v255:usedef v247:use
  Mov64MR [v242+-*1+24 x0 f0 m0 c-] v244:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v255:use
  compare-branch #70 #4 v254:use v254:use L23 L24
B23:
  Mov32RI v265:def #540
  Mov32RI v266:def #0
  Mov32RI v267:def #0
  Mov64RR v268:def p0.15:use
  Mov64RR v269:def p0.14:use
  call-stub #26 v268:use v269:use v265:use v266:use v267:use #0 ? v270:def v271:def
  Test64RR v270:use v270:use
  trap-if-pending #5
  Jmp L25
B24:
  Mov64RM v256:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v257:def [v256+-*1+0 x0 f0 m0 c-]
  Mov32RM v258:def [v256+-*1+8 x0 f0 m0 c-]
  Mov64RM v259:def [v256+-*1+16 x0 f0 m0 c-]
  Mov64RM v260:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v261:def [v260+-*1+0 x0 f0 m0 c-]
  Mov64RR v262:def v254:use
  Shr64RI8 v262:usedef #32
  Mov32RR v263:def v262:use
  Sub32RR v263:usedef v258:use
  Lea64RM v264:def [v263+-*1+4 x0 f0 m0 c-]
  Cmp64RR v264:use v259:use
  trap-if #7 #28
  Mov32MR [v257+v262*1+0 x0 f0 m0 c-] v261:use
  Jmp L25
B25:
  Mov64RM v273:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v272:use #0 #0 #0 #0
constants: 0x0
register constants: 0x21b 0x0 0x0 0x21c 0x0 0x0 0x21c 0x1 0x0 0x10008 0x0 0x221 0x2 0x0 0x222 0x2 0x0 0x3 0x223 0x2 0x3 0x224 0x2 0x0 0x21c 0x0 0x0
)text" },
    { "allocations stub",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+24 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+24 x0 f0 m0 c-]
  Cmp64RM v5:use [v3+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v8:use #1
  Setcc8R #3 v9:def
  Movzx32R8 v10:def v9:use
  Mov64RM v11:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v12:def [v11+-*1+7 x0 f0 m0 c-]
  Test32RR v12:use v12:use
  Setcc8R #4 v13:def
  Movzx32R8 v14:def v13:use
  And32RR v7:usedef v10:use
  And32RR v7:usedef v14:use
  Mov64RR v15:def v4:use
  Shl64RI8 v15:usedef #32
  Or64RI v15:usedef #1796
  Mov64RR v16:def v8:use
  Sub64RI v16:usedef #1
  Test32RR v7:use v7:use
  Cmovcc64RM #4 v15:usedef k0.0
  Cmovcc64RR #4 v5:usedef v4:use
  Cmovcc64RR #4 v16:usedef v8:use
  Mov64MR [v3+-*1+24 x0 f0 m0 c-] v5:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v16:use
  compare-branch #70 #4 v15:use v15:use L2 L3
B2:
  Mov64RM v26:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v26+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v26+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v26+-*1+16 x0 f0 m0 c-] v1:use
  Mov32RI v27:def #539
  Mov32RI v28:def #0
  Mov32RI v29:def #0
  Mov64RR v30:def p0.15:use
  Mov64RR v31:def p0.14:use
  call-stub #26 v30:use v31:use v27:use v28:use v29:use #0 ? v32:def v33:def
  Test64RR v32:use v32:use
  trap-if-pending #5
  Jmp L4
B3:
  Mov64RM v17:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+0 x0 f0 m0 c-]
  Mov32RM v19:def [v17+-*1+8 x0 f0 m0 c-]
  Mov64RM v20:def [v17+-*1+16 x0 f0 m0 c-]
  Mov64RR v21:def v15:use
  Shr64RI8 v21:usedef #32
  Mov32RR v22:def v21:use
  Sub32RR v22:usedef v19:use
  Lea64RM v23:def [v22+-*1+24 x0 f0 m0 c-]
  Cmp64RR v23:use v20:use
  trap-if #7 #28
  Mov64MR [v18+v21*1+16 x0 f0 m0 c-] v1:use
  Mov32MR [v18+v21*1+8 x0 f0 m0 c-] v0:use
  Mov64RM v24:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v25:def [v24+-*1+0 x0 f0 m0 c-]
  Mov32MR [v18+v21*1+0 x0 f0 m0 c-] v25:use
  Jmp L4
B4:
  Mov64RM v35:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v36:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+24 x0 f0 m0 c-]
  Lea64RM v38:def [v37+-*1+24 x0 f0 m0 c-]
  Cmp64RM v38:use [v36+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v39:def
  Movzx32R8 v40:def v39:use
  Mov64RM v41:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v41:use #1
  Setcc8R #3 v42:def
  Movzx32R8 v43:def v42:use
  Mov64RM v44:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v45:def [v44+-*1+7 x0 f0 m0 c-]
  Test32RR v45:use v45:use
  Setcc8R #4 v46:def
  Movzx32R8 v47:def v46:use
  And32RR v40:usedef v43:use
  And32RR v40:usedef v47:use
  Mov64RR v48:def v37:use
  Shl64RI8 v48:usedef #32
  Or64RI v48:usedef #1796
  Mov64RR v49:def v41:use
  Sub64RI v49:usedef #1
  Test32RR v40:use v40:use
  Cmovcc64RM #4 v48:usedef k0.0
  Cmovcc64RR #4 v38:usedef v37:use
  Cmovcc64RR #4 v49:usedef v41:use
  Mov64MR [v36+-*1+24 x0 f0 m0 c-] v38:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v49:use
  compare-branch #70 #4 v48:use v48:use L5 L6
B5:
  Mov32RI v59:def #540
  Mov32RI v60:def #0
  Mov32RI v61:def #0
  Mov64RR v62:def p0.15:use
  Mov64RR v63:def p0.14:use
  call-stub #26 v62:use v63:use v59:use v60:use v61:use #0 ? v64:def v65:def
  Test64RR v64:use v64:use
  trap-if-pending #5
  Jmp L7
B6:
  Mov64RM v50:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+0 x0 f0 m0 c-]
  Mov32RM v52:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v53:def [v50+-*1+16 x0 f0 m0 c-]
  Mov64RM v54:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v55:def [v54+-*1+0 x0 f0 m0 c-]
  Mov64RR v56:def v48:use
  Shr64RI8 v56:usedef #32
  Mov32RR v57:def v56:use
  Sub32RR v57:usedef v52:use
  Lea64RM v58:def [v57+-*1+4 x0 f0 m0 c-]
  Cmp64RR v58:use v53:use
  trap-if #7 #28
  Mov32MR [v51+v56*1+0 x0 f0 m0 c-] v55:use
  Jmp L7
B7:
  Mov64RM v67:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v68:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v69:def [v68+-*1+24 x0 f0 m0 c-]
  Lea64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Cmp64RM v70:use [v68+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Mov64RM v73:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v73:use #1
  Setcc8R #3 v74:def
  Movzx32R8 v75:def v74:use
  Mov64RM v76:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v77:def [v76+-*1+7 x0 f0 m0 c-]
  Test32RR v77:use v77:use
  Setcc8R #4 v78:def
  Movzx32R8 v79:def v78:use
  And32RR v72:usedef v75:use
  And32RR v72:usedef v79:use
  Mov64RR v80:def v69:use
  Shl64RI8 v80:usedef #32
  Or64RI v80:usedef #1796
  Mov64RR v81:def v73:use
  Sub64RI v81:usedef #1
  Test32RR v72:use v72:use
  Cmovcc64RM #4 v80:usedef k0.0
  Cmovcc64RR #4 v70:usedef v69:use
  Cmovcc64RR #4 v81:usedef v73:use
  Mov64MR [v68+-*1+24 x0 f0 m0 c-] v70:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v81:use
  compare-branch #70 #4 v80:use v80:use L8 L9
B8:
  Mov32RI v91:def #540
  Mov32RI v92:def #1
  Mov32RI v93:def #0
  Mov64RR v94:def p0.15:use
  Mov64RR v95:def p0.14:use
  call-stub #26 v94:use v95:use v91:use v92:use v93:use #0 ? v96:def v97:def
  Test64RR v96:use v96:use
  trap-if-pending #5
  Jmp L10
B9:
  Mov64RM v82:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v83:def [v82+-*1+0 x0 f0 m0 c-]
  Mov32RM v84:def [v82+-*1+8 x0 f0 m0 c-]
  Mov64RM v85:def [v82+-*1+16 x0 f0 m0 c-]
  Mov64RM v86:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v87:def [v86+-*1+4 x0 f0 m0 c-]
  Mov64RR v88:def v80:use
  Shr64RI8 v88:usedef #32
  Mov32RR v89:def v88:use
  Sub32RR v89:usedef v84:use
  Lea64RM v90:def [v89+-*1+4 x0 f0 m0 c-]
  Cmp64RR v90:use v85:use
  trap-if #7 #28
  Mov32MR [v83+v88*1+0 x0 f0 m0 c-] v87:use
  Jmp L10
B10:
  Mov64RM v99:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v100:def v0:use
  Mov64RR v101:def v100:use
  Shl64RI8 v101:usedef #2
  Lea64RM v102:def [v101+-*1+23 x0 f0 m0 c-]
  Mov64RR v103:def v102:use
  And64RI8 v103:usedef #-8
  Mov32RI v104:def #65544
  Mov64RR v105:def v103:use
  Mov64RR v106:def v104:use
  Cmp32RI8 v0:use #64
  Cmovcc64RR #7 v105:usedef v106:use
  Mov64RM v107:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v108:def [v107+-*1+24 x0 f0 m0 c-]
  Mov64RR v109:def v108:use
  Add64RR v109:usedef v105:use
  Mov64RR v110:def v105:use
  Add64RI v110:usedef #63
  Shr64RI8 v110:usedef #6
  Cmp64RM v109:use [v107+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v111:def
  Movzx32R8 v112:def v111:use
  Mov64RM v113:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v113:use v110:use
  Setcc8R #3 v114:def
  Movzx32R8 v115:def v114:use
  Mov64RM v116:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v117:def [v116+-*1+7 x0 f0 m0 c-]
  Test32RR v117:use v117:use
  Setcc8R #4 v118:def
  Movzx32R8 v119:def v118:use
  And32RR v112:usedef v115:use
  And32RR v112:usedef v119:use
  Mov64RR v120:def v108:use
  Shl64RI8 v120:usedef #32
  Or64RI v120:usedef #1797
  Mov64RR v121:def v113:use
  Sub64RR v121:usedef v110:use
  Test32RR v112:use v112:use
  Cmovcc64RM #4 v120:usedef k0.0
  Cmovcc64RR #4 v109:usedef v108:use
  Cmovcc64RR #4 v121:usedef v113:use
  Mov64MR [v107+-*1+24 x0 f0 m0 c-] v109:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v121:use
  compare-branch #70 #4 v120:use v120:use L11 L12
B11:
  Mov64RM v146:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v146+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v146+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v147:def #545
  Mov32RI v148:def #2
  Mov32RI v149:def #0
  Mov64RR v150:def p0.15:use
  Mov64RR v151:def p0.14:use
  call-stub #26 v150:use v151:use v147:use v148:use v149:use #0 ? v152:def v153:def
  Test64RR v152:use v152:use
  trap-if-pending #5
  Jmp L16
B12:
  Mov64RM v122:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v123:def [v122+-*1+0 x0 f0 m0 c-]
  Mov32RM v124:def [v122+-*1+8 x0 f0 m0 c-]
  Mov64RM v125:def [v122+-*1+16 x0 f0 m0 c-]
  Mov64RM v126:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v127:def [v126+-*1+8 x0 f0 m0 c-]
  Mov64RR v128:def v120:use
  Shr64RI8 v128:usedef #32
  Mov32RR v129:def v128:use
  Sub32RR v129:usedef v124:use
  Lea64RM v130:def [v129+-*1+4 x0 f0 m0 c-]
  Cmp64RR v130:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+0 x0 f0 m0 c-] v127:use
  Lea64RM v131:def [v129+-*1+12 x0 f0 m0 c-]
  Cmp64RR v131:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+8 x0 f0 m0 c-] v0:use
  Mov32RI v132:def #0
  Jmp L13
B13:
  compare-branch #57 #2 v133:use v0:use L14 L15
B14:
  Mov64RM v134:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v135:def [v134+-*1+0 x0 f0 m0 c-]
  Mov32RM v136:def [v134+-*1+8 x0 f0 m0 c-]
  Mov64RM v137:def [v134+-*1+16 x0 f0 m0 c-]
  Mov64RR v138:def v120:use
  Shr64RI8 v138:usedef #32
  Mov32RR v139:def v138:use
  Sub32RR v139:usedef v136:use
  Lea64RM v140:def [v139+-*1+16 x0 f0 m0 c-]
  Cmp64RR v140:use v137:use
  trap-if #7 #28
  Mov32RM v141:def [v135+v138*1+8 x0 f0 m0 c-]
  Mov32RR v142:def v133:use
  Cmp32RR v142:use v141:use
  trap-if #3 #23
  Cmovcc64RM #3 v142:usedef k0.0
  Lea64RM v143:def [v139+v142*4+20 x0 f0 m0 c-]
  Cmp64RR v143:use v137:use
  trap-if #7 #28
  Lea64RM v144:def [v135+v142*4+0 x0 f0 m0 c-]
  Mov32MR [v144+v138*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v145:def [v133+-*1+1 x0 f0 m0 c-]
  Jmp L13
B15:
  Jmp L16
B16:
  Mov64RM v155:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v156:def v0:use
  Mov64RR v157:def v156:use
  Shl64RI8 v157:usedef #2
  Lea64RM v158:def [v157+-*1+23 x0 f0 m0 c-]
  Mov64RR v159:def v158:use
  And64RI8 v159:usedef #-8
  Mov64RM v160:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v161:def [v160+-*1+24 x0 f0 m0 c-]
  Mov64RR v162:def v161:use
  Add64RR v162:usedef v159:use
  Mov64RR v163:def v159:use
  Add64RI v163:usedef #63
  Shr64RI8 v163:usedef #6
  Cmp64RM v162:use [v160+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v164:def
  Movzx32R8 v165:def v164:use
  Mov64RM v166:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v166:use v163:use
  Setcc8R #3 v167:def
  Movzx32R8 v168:def v167:use
  Mov64RM v169:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v170:def [v169+-*1+7 x0 f0 m0 c-]
  Test32RR v170:use v170:use
  Setcc8R #4 v171:def
  Movzx32R8 v172:def v171:use
  And32RR v165:usedef v168:use
  And32RR v165:usedef v172:use
  Mov64RR v173:def v161:use
  Shl64RI8 v173:usedef #32
  Or64RI v173:usedef #1797
  Mov64RR v174:def v166:use
  Sub64RR v174:usedef v163:use
  Test32RR v165:use v165:use
  Cmovcc64RM #4 v173:usedef k0.0
  Cmovcc64RR #4 v162:usedef v161:use
  Cmovcc64RR #4 v174:usedef v166:use
  Mov64MR [v160+-*1+24 x0 f0 m0 c-] v162:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v174:use
  compare-branch #70 #4 v173:use v173:use L17 L18
B17:
  Mov64RM v185:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v185+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v185+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v185+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v186:def #546
  Mov32RI v187:def #2
  Mov32RI v188:def #0
  Mov64RR v189:def p0.15:use
  Mov64RR v190:def p0.14:use
  call-stub #26 v189:use v190:use v186:use v187:use v188:use #0 ? v191:def v192:def
  Test64RR v191:use v191:use
  trap-if-pending #5
  Jmp L19
B18:
  Mov64RM v175:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v176:def [v175+-*1+0 x0 f0 m0 c-]
  Mov32RM v177:def [v175+-*1+8 x0 f0 m0 c-]
  Mov64RM v178:def [v175+-*1+16 x0 f0 m0 c-]
  Mov64RM v179:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v180:def [v179+-*1+8 x0 f0 m0 c-]
  Mov64RR v181:def v173:use
  Shr64RI8 v181:usedef #32
  Mov32RR v182:def v181:use
  Sub32RR v182:usedef v177:use
  Lea64RM v183:def [v182+-*1+4 x0 f0 m0 c-]
  Cmp64RR v183:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+0 x0 f0 m0 c-] v180:use
  Lea64RM v184:def [v182+-*1+12 x0 f0 m0 c-]
  Cmp64RR v184:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+8 x0 f0 m0 c-] v0:use
  Jmp L19
B19:
  Mov64RM v194:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v195:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v196:def [v195+-*1+24 x0 f0 m0 c-]
  Lea64RM v197:def [v196+-*1+32 x0 f0 m0 c-]
  Cmp64RM v197:use [v195+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v198:def
  Movzx32R8 v199:def v198:use
  Mov64RM v200:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v200:use #1
  Setcc8R #3 v201:def
  Movzx32R8 v202:def v201:use
  Mov64RM v203:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v204:def [v203+-*1+7 x0 f0 m0 c-]
  Test32RR v204:use v204:use
  Setcc8R #4 v205:def
  Movzx32R8 v206:def v205:use
  And32RR v199:usedef v202:use
  And32RR v199:usedef v206:use
  Mov64RR v207:def v196:use
  Shl64RI8 v207:usedef #32
  Or64RI v207:usedef #1797
  Mov64RR v208:def v200:use
  Sub64RI v208:usedef #1
  Test32RR v199:use v199:use
  Cmovcc64RM #4 v207:usedef k0.0
  Cmovcc64RR #4 v197:usedef v196:use
  Cmovcc64RR #4 v208:usedef v200:use
  Mov64MR [v195+-*1+24 x0 f0 m0 c-] v197:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v208:use
  compare-branch #70 #4 v207:use v207:use L20 L21
B20:
  Mov64RM v223:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v223+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+32 x0 f0 m0 c-] v0:use
  Mov32RI v224:def #547
  Mov32RI v225:def #2
  Mov32RI v226:def #3
  Mov64RR v227:def p0.15:use
  Mov64RR v228:def p0.14:use
  call-stub #26 v227:use v228:use v224:use v225:use v226:use #0 ? v229:def v230:def
  Test64RR v229:use v229:use
  trap-if-pending #5
  Jmp L22
B21:
  Mov64RM v209:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v210:def [v209+-*1+0 x0 f0 m0 c-]
  Mov32RM v211:def [v209+-*1+8 x0 f0 m0 c-]
  Mov64RM v212:def [v209+-*1+16 x0 f0 m0 c-]
  Mov64RM v213:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v214:def [v213+-*1+8 x0 f0 m0 c-]
  Mov64RR v215:def v207:use
  Shr64RI8 v215:usedef #32
  Mov32RR v216:def v215:use
  Sub32RR v216:usedef v211:use
  Lea64RM v217:def [v216+-*1+4 x0 f0 m0 c-]
  Cmp64RR v217:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+0 x0 f0 m0 c-] v214:use
  Mov32RI v218:def #3
  Lea64RM v219:def [v216+-*1+12 x0 f0 m0 c-]
  Cmp64RR v219:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+8 x0 f0 m0 c-] v218:use
  Lea64RM v220:def [v216+-*1+20 x0 f0 m0 c-]
  Cmp64RR v220:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+16 x0 f0 m0 c-] v0:use
  Lea64RM v221:def [v216+-*1+24 x0 f0 m0 c-]
  Cmp64RR v221:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+20 x0 f0 m0 c-] v0:use
  Lea64RM v222:def [v216+-*1+28 x0 f0 m0 c-]
  Cmp64RR v222:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+24 x0 f0 m0 c-] v0:use
  Jmp L22
B22:
  Mov64RM v232:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v233:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v233+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v233+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v234:def #548
  Mov32RI v235:def #2
)text" R"text(  Mov32RI v236:def #0
  Mov64RR v237:def p0.15:use
  Mov64RR v238:def p0.14:use
  call-stub #26 v237:use v238:use v234:use v235:use v236:use #0 ? v239:def v240:def
  Test64RR v239:use v239:use
  trap-if-pending #5
  Mov64RM v241:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v242:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v243:def [v242+-*1+24 x0 f0 m0 c-]
  Lea64RM v244:def [v243+-*1+24 x0 f0 m0 c-]
  Cmp64RM v244:use [v242+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v245:def
  Movzx32R8 v246:def v245:use
  Mov64RM v247:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v247:use #1
  Setcc8R #3 v248:def
  Movzx32R8 v249:def v248:use
  Mov64RM v250:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v251:def [v250+-*1+7 x0 f0 m0 c-]
  Test32RR v251:use v251:use
  Setcc8R #4 v252:def
  Movzx32R8 v253:def v252:use
  And32RR v246:usedef v249:use
  And32RR v246:usedef v253:use
  Mov64RR v254:def v243:use
  Shl64RI8 v254:usedef #32
  Or64RI v254:usedef #1796
  Mov64RR v255:def v247:use
  Sub64RI v255:usedef #1
  Test32RR v246:use v246:use
  Cmovcc64RM #4 v254:usedef k0.0
  Cmovcc64RR #4 v244:usedef v243:use
  Cmovcc64RR #4 v255:usedef v247:use
  Mov64MR [v242+-*1+24 x0 f0 m0 c-] v244:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v255:use
  compare-branch #70 #4 v254:use v254:use L23 L24
B23:
  Mov32RI v265:def #540
  Mov32RI v266:def #0
  Mov32RI v267:def #0
  Mov64RR v268:def p0.15:use
  Mov64RR v269:def p0.14:use
  call-stub #26 v268:use v269:use v265:use v266:use v267:use #0 ? v270:def v271:def
  Test64RR v270:use v270:use
  trap-if-pending #5
  Jmp L25
B24:
  Mov64RM v256:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v257:def [v256+-*1+0 x0 f0 m0 c-]
  Mov32RM v258:def [v256+-*1+8 x0 f0 m0 c-]
  Mov64RM v259:def [v256+-*1+16 x0 f0 m0 c-]
  Mov64RM v260:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v261:def [v260+-*1+0 x0 f0 m0 c-]
  Mov64RR v262:def v254:use
  Shr64RI8 v262:usedef #32
  Mov32RR v263:def v262:use
  Sub32RR v263:usedef v258:use
  Lea64RM v264:def [v263+-*1+4 x0 f0 m0 c-]
  Cmp64RR v264:use v259:use
  trap-if #7 #28
  Mov32MR [v257+v262*1+0 x0 f0 m0 c-] v261:use
  Jmp L25
B25:
  Mov64RM v273:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v272:use #0 #0 #0 #0
constants: 0x0
register constants: 0x21b 0x0 0x0 0x21c 0x0 0x0 0x21c 0x1 0x0 0x10008 0x0 0x221 0x2 0x0 0x222 0x2 0x0 0x3 0x223 0x2 0x3 0x224 0x2 0x0 0x21c 0x0 0x0
)text" },
    { "allocations stub array",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+24 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+24 x0 f0 m0 c-]
  Cmp64RM v5:use [v3+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v8:use #1
  Setcc8R #3 v9:def
  Movzx32R8 v10:def v9:use
  Mov64RM v11:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v12:def [v11+-*1+7 x0 f0 m0 c-]
  Test32RR v12:use v12:use
  Setcc8R #4 v13:def
  Movzx32R8 v14:def v13:use
  And32RR v7:usedef v10:use
  And32RR v7:usedef v14:use
  Mov64RR v15:def v4:use
  Shl64RI8 v15:usedef #32
  Or64RI v15:usedef #1796
  Mov64RR v16:def v8:use
  Sub64RI v16:usedef #1
  Test32RR v7:use v7:use
  Cmovcc64RM #4 v15:usedef k0.0
  Cmovcc64RR #4 v5:usedef v4:use
  Cmovcc64RR #4 v16:usedef v8:use
  Mov64MR [v3+-*1+24 x0 f0 m0 c-] v5:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v16:use
  compare-branch #70 #4 v15:use v15:use L2 L3
B2:
  Mov64RM v26:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v26+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v26+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v26+-*1+16 x0 f0 m0 c-] v1:use
  Mov32RI v27:def #539
  Mov32RI v28:def #0
  Mov32RI v29:def #0
  Mov64RR v30:def p0.15:use
  Mov64RR v31:def p0.14:use
  call-stub #26 v30:use v31:use v27:use v28:use v29:use #0 ? v32:def v33:def
  Test64RR v32:use v32:use
  trap-if-pending #5
  Jmp L4
B3:
  Mov64RM v17:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+0 x0 f0 m0 c-]
  Mov32RM v19:def [v17+-*1+8 x0 f0 m0 c-]
  Mov64RM v20:def [v17+-*1+16 x0 f0 m0 c-]
  Mov64RR v21:def v15:use
  Shr64RI8 v21:usedef #32
  Mov32RR v22:def v21:use
  Sub32RR v22:usedef v19:use
  Lea64RM v23:def [v22+-*1+24 x0 f0 m0 c-]
  Cmp64RR v23:use v20:use
  trap-if #7 #28
  Mov64MR [v18+v21*1+16 x0 f0 m0 c-] v1:use
  Mov32MR [v18+v21*1+8 x0 f0 m0 c-] v0:use
  Mov64RM v24:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v25:def [v24+-*1+0 x0 f0 m0 c-]
  Mov32MR [v18+v21*1+0 x0 f0 m0 c-] v25:use
  Jmp L4
B4:
  Mov64RM v35:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v36:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v37:def [v36+-*1+24 x0 f0 m0 c-]
  Lea64RM v38:def [v37+-*1+24 x0 f0 m0 c-]
  Cmp64RM v38:use [v36+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v39:def
  Movzx32R8 v40:def v39:use
  Mov64RM v41:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v41:use #1
  Setcc8R #3 v42:def
  Movzx32R8 v43:def v42:use
  Mov64RM v44:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v45:def [v44+-*1+7 x0 f0 m0 c-]
  Test32RR v45:use v45:use
  Setcc8R #4 v46:def
  Movzx32R8 v47:def v46:use
  And32RR v40:usedef v43:use
  And32RR v40:usedef v47:use
  Mov64RR v48:def v37:use
  Shl64RI8 v48:usedef #32
  Or64RI v48:usedef #1796
  Mov64RR v49:def v41:use
  Sub64RI v49:usedef #1
  Test32RR v40:use v40:use
  Cmovcc64RM #4 v48:usedef k0.0
  Cmovcc64RR #4 v38:usedef v37:use
  Cmovcc64RR #4 v49:usedef v41:use
  Mov64MR [v36+-*1+24 x0 f0 m0 c-] v38:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v49:use
  compare-branch #70 #4 v48:use v48:use L5 L6
B5:
  Mov32RI v59:def #540
  Mov32RI v60:def #0
  Mov32RI v61:def #0
  Mov64RR v62:def p0.15:use
  Mov64RR v63:def p0.14:use
  call-stub #26 v62:use v63:use v59:use v60:use v61:use #0 ? v64:def v65:def
  Test64RR v64:use v64:use
  trap-if-pending #5
  Jmp L7
B6:
  Mov64RM v50:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v51:def [v50+-*1+0 x0 f0 m0 c-]
  Mov32RM v52:def [v50+-*1+8 x0 f0 m0 c-]
  Mov64RM v53:def [v50+-*1+16 x0 f0 m0 c-]
  Mov64RM v54:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v55:def [v54+-*1+0 x0 f0 m0 c-]
  Mov64RR v56:def v48:use
  Shr64RI8 v56:usedef #32
  Mov32RR v57:def v56:use
  Sub32RR v57:usedef v52:use
  Lea64RM v58:def [v57+-*1+4 x0 f0 m0 c-]
  Cmp64RR v58:use v53:use
  trap-if #7 #28
  Mov32MR [v51+v56*1+0 x0 f0 m0 c-] v55:use
  Jmp L7
B7:
  Mov64RM v67:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v68:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v69:def [v68+-*1+24 x0 f0 m0 c-]
  Lea64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Cmp64RM v70:use [v68+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Mov64RM v73:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v73:use #1
  Setcc8R #3 v74:def
  Movzx32R8 v75:def v74:use
  Mov64RM v76:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v77:def [v76+-*1+7 x0 f0 m0 c-]
  Test32RR v77:use v77:use
  Setcc8R #4 v78:def
  Movzx32R8 v79:def v78:use
  And32RR v72:usedef v75:use
  And32RR v72:usedef v79:use
  Mov64RR v80:def v69:use
  Shl64RI8 v80:usedef #32
  Or64RI v80:usedef #1796
  Mov64RR v81:def v73:use
  Sub64RI v81:usedef #1
  Test32RR v72:use v72:use
  Cmovcc64RM #4 v80:usedef k0.0
  Cmovcc64RR #4 v70:usedef v69:use
  Cmovcc64RR #4 v81:usedef v73:use
  Mov64MR [v68+-*1+24 x0 f0 m0 c-] v70:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v81:use
  compare-branch #70 #4 v80:use v80:use L8 L9
B8:
  Mov32RI v91:def #540
  Mov32RI v92:def #1
  Mov32RI v93:def #0
  Mov64RR v94:def p0.15:use
  Mov64RR v95:def p0.14:use
  call-stub #26 v94:use v95:use v91:use v92:use v93:use #0 ? v96:def v97:def
  Test64RR v96:use v96:use
  trap-if-pending #5
  Jmp L10
B9:
  Mov64RM v82:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v83:def [v82+-*1+0 x0 f0 m0 c-]
  Mov32RM v84:def [v82+-*1+8 x0 f0 m0 c-]
  Mov64RM v85:def [v82+-*1+16 x0 f0 m0 c-]
  Mov64RM v86:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v87:def [v86+-*1+4 x0 f0 m0 c-]
  Mov64RR v88:def v80:use
  Shr64RI8 v88:usedef #32
  Mov32RR v89:def v88:use
  Sub32RR v89:usedef v84:use
  Lea64RM v90:def [v89+-*1+4 x0 f0 m0 c-]
  Cmp64RR v90:use v85:use
  trap-if #7 #28
  Mov32MR [v83+v88*1+0 x0 f0 m0 c-] v87:use
  Jmp L10
B10:
  Mov64RM v99:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v100:def v0:use
  Mov64RR v101:def v100:use
  Shl64RI8 v101:usedef #2
  Lea64RM v102:def [v101+-*1+23 x0 f0 m0 c-]
  Mov64RR v103:def v102:use
  And64RI8 v103:usedef #-8
  Mov32RI v104:def #65544
  Mov64RR v105:def v103:use
  Mov64RR v106:def v104:use
  Cmp32RI8 v0:use #64
  Cmovcc64RR #7 v105:usedef v106:use
  Mov64RM v107:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v108:def [v107+-*1+24 x0 f0 m0 c-]
  Mov64RR v109:def v108:use
  Add64RR v109:usedef v105:use
  Mov64RR v110:def v105:use
  Add64RI v110:usedef #63
  Shr64RI8 v110:usedef #6
  Cmp64RM v109:use [v107+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v111:def
  Movzx32R8 v112:def v111:use
  Mov64RM v113:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v113:use v110:use
  Setcc8R #3 v114:def
  Movzx32R8 v115:def v114:use
  Mov64RM v116:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v117:def [v116+-*1+7 x0 f0 m0 c-]
  Test32RR v117:use v117:use
  Setcc8R #4 v118:def
  Movzx32R8 v119:def v118:use
  And32RR v112:usedef v115:use
  And32RR v112:usedef v119:use
  Mov64RR v120:def v108:use
  Shl64RI8 v120:usedef #32
  Or64RI v120:usedef #1797
  Mov64RR v121:def v113:use
  Sub64RR v121:usedef v110:use
  Test32RR v112:use v112:use
  Cmovcc64RM #4 v120:usedef k0.0
  Cmovcc64RR #4 v109:usedef v108:use
  Cmovcc64RR #4 v121:usedef v113:use
  Mov64MR [v107+-*1+24 x0 f0 m0 c-] v109:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v121:use
  compare-branch #70 #4 v120:use v120:use L11 L12
B11:
  Mov64RM v146:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v146+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v146+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v146+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v146+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v147:def #545
  Mov32RI v148:def #2
  Mov32RI v149:def #0
  Mov64RR v150:def p0.15:use
  Mov64RR v151:def p0.14:use
  call-stub #26 v150:use v151:use v147:use v148:use v149:use #0 ? v152:def v153:def
  Test64RR v152:use v152:use
  trap-if-pending #5
  Jmp L16
B12:
  Mov64RM v122:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v123:def [v122+-*1+0 x0 f0 m0 c-]
  Mov32RM v124:def [v122+-*1+8 x0 f0 m0 c-]
  Mov64RM v125:def [v122+-*1+16 x0 f0 m0 c-]
  Mov64RM v126:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v127:def [v126+-*1+8 x0 f0 m0 c-]
  Mov64RR v128:def v120:use
  Shr64RI8 v128:usedef #32
  Mov32RR v129:def v128:use
  Sub32RR v129:usedef v124:use
  Lea64RM v130:def [v129+-*1+4 x0 f0 m0 c-]
  Cmp64RR v130:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+0 x0 f0 m0 c-] v127:use
  Lea64RM v131:def [v129+-*1+12 x0 f0 m0 c-]
  Cmp64RR v131:use v125:use
  trap-if #7 #28
  Mov32MR [v123+v128*1+8 x0 f0 m0 c-] v0:use
  Mov32RI v132:def #0
  Jmp L13
B13:
  compare-branch #57 #2 v133:use v0:use L14 L15
B14:
  Mov64RM v134:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v135:def [v134+-*1+0 x0 f0 m0 c-]
  Mov32RM v136:def [v134+-*1+8 x0 f0 m0 c-]
  Mov64RM v137:def [v134+-*1+16 x0 f0 m0 c-]
  Mov64RR v138:def v120:use
  Shr64RI8 v138:usedef #32
  Mov32RR v139:def v138:use
  Sub32RR v139:usedef v136:use
  Lea64RM v140:def [v139+-*1+16 x0 f0 m0 c-]
  Cmp64RR v140:use v137:use
  trap-if #7 #28
  Mov32RM v141:def [v135+v138*1+8 x0 f0 m0 c-]
  Mov32RR v142:def v133:use
  Cmp32RR v142:use v141:use
  trap-if #3 #23
  Cmovcc64RM #3 v142:usedef k0.0
  Lea64RM v143:def [v139+v142*4+20 x0 f0 m0 c-]
  Cmp64RR v143:use v137:use
  trap-if #7 #28
  Lea64RM v144:def [v135+v142*4+0 x0 f0 m0 c-]
  Mov32MR [v144+v138*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v145:def [v133+-*1+1 x0 f0 m0 c-]
  Jmp L13
B15:
  Jmp L16
B16:
  Mov64RM v155:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v156:def v0:use
  Mov64RR v157:def v156:use
  Shl64RI8 v157:usedef #2
  Lea64RM v158:def [v157+-*1+23 x0 f0 m0 c-]
  Mov64RR v159:def v158:use
  And64RI8 v159:usedef #-8
  Mov64RM v160:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v161:def [v160+-*1+24 x0 f0 m0 c-]
  Mov64RR v162:def v161:use
  Add64RR v162:usedef v159:use
  Mov64RR v163:def v159:use
  Add64RI v163:usedef #63
  Shr64RI8 v163:usedef #6
  Cmp64RM v162:use [v160+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v164:def
  Movzx32R8 v165:def v164:use
  Mov64RM v166:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v166:use v163:use
  Setcc8R #3 v167:def
  Movzx32R8 v168:def v167:use
  Mov64RM v169:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v170:def [v169+-*1+7 x0 f0 m0 c-]
  Test32RR v170:use v170:use
  Setcc8R #4 v171:def
  Movzx32R8 v172:def v171:use
  And32RR v165:usedef v168:use
  And32RR v165:usedef v172:use
  Mov64RR v173:def v161:use
  Shl64RI8 v173:usedef #32
  Or64RI v173:usedef #1797
  Mov64RR v174:def v166:use
  Sub64RR v174:usedef v163:use
  Test32RR v165:use v165:use
  Cmovcc64RM #4 v173:usedef k0.0
  Cmovcc64RR #4 v162:usedef v161:use
  Cmovcc64RR #4 v174:usedef v166:use
  Mov64MR [v160+-*1+24 x0 f0 m0 c-] v162:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v174:use
  compare-branch #70 #4 v173:use v173:use L17 L18
B17:
  Mov64RM v185:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v185+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v185+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v185+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v186:def #546
  Mov32RI v187:def #2
  Mov32RI v188:def #0
  Mov64RR v189:def p0.15:use
  Mov64RR v190:def p0.14:use
  call-stub #26 v189:use v190:use v186:use v187:use v188:use #0 ? v191:def v192:def
  Test64RR v191:use v191:use
  trap-if-pending #5
  Jmp L19
B18:
  Mov64RM v175:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v176:def [v175+-*1+0 x0 f0 m0 c-]
  Mov32RM v177:def [v175+-*1+8 x0 f0 m0 c-]
  Mov64RM v178:def [v175+-*1+16 x0 f0 m0 c-]
  Mov64RM v179:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v180:def [v179+-*1+8 x0 f0 m0 c-]
  Mov64RR v181:def v173:use
  Shr64RI8 v181:usedef #32
  Mov32RR v182:def v181:use
  Sub32RR v182:usedef v177:use
  Lea64RM v183:def [v182+-*1+4 x0 f0 m0 c-]
  Cmp64RR v183:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+0 x0 f0 m0 c-] v180:use
  Lea64RM v184:def [v182+-*1+12 x0 f0 m0 c-]
  Cmp64RR v184:use v178:use
  trap-if #7 #28
  Mov32MR [v176+v181*1+8 x0 f0 m0 c-] v0:use
  Jmp L19
B19:
  Mov64RM v194:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v195:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v196:def [v195+-*1+24 x0 f0 m0 c-]
  Lea64RM v197:def [v196+-*1+32 x0 f0 m0 c-]
  Cmp64RM v197:use [v195+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v198:def
  Movzx32R8 v199:def v198:use
  Mov64RM v200:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v200:use #1
  Setcc8R #3 v201:def
  Movzx32R8 v202:def v201:use
  Mov64RM v203:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v204:def [v203+-*1+7 x0 f0 m0 c-]
  Test32RR v204:use v204:use
  Setcc8R #4 v205:def
  Movzx32R8 v206:def v205:use
  And32RR v199:usedef v202:use
  And32RR v199:usedef v206:use
  Mov64RR v207:def v196:use
  Shl64RI8 v207:usedef #32
  Or64RI v207:usedef #1797
  Mov64RR v208:def v200:use
  Sub64RI v208:usedef #1
  Test32RR v199:use v199:use
  Cmovcc64RM #4 v207:usedef k0.0
  Cmovcc64RR #4 v197:usedef v196:use
  Cmovcc64RR #4 v208:usedef v200:use
  Mov64MR [v195+-*1+24 x0 f0 m0 c-] v197:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v208:use
  compare-branch #70 #4 v207:use v207:use L20 L21
B20:
  Mov64RM v223:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v223+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v223+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v223+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v223+-*1+32 x0 f0 m0 c-] v0:use
  Mov32RI v224:def #547
  Mov32RI v225:def #2
  Mov32RI v226:def #3
  Mov64RR v227:def p0.15:use
  Mov64RR v228:def p0.14:use
  call-stub #26 v227:use v228:use v224:use v225:use v226:use #0 ? v229:def v230:def
  Test64RR v229:use v229:use
  trap-if-pending #5
  Jmp L22
B21:
  Mov64RM v209:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v210:def [v209+-*1+0 x0 f0 m0 c-]
  Mov32RM v211:def [v209+-*1+8 x0 f0 m0 c-]
  Mov64RM v212:def [v209+-*1+16 x0 f0 m0 c-]
  Mov64RM v213:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v214:def [v213+-*1+8 x0 f0 m0 c-]
  Mov64RR v215:def v207:use
  Shr64RI8 v215:usedef #32
  Mov32RR v216:def v215:use
  Sub32RR v216:usedef v211:use
  Lea64RM v217:def [v216+-*1+4 x0 f0 m0 c-]
  Cmp64RR v217:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+0 x0 f0 m0 c-] v214:use
  Mov32RI v218:def #3
  Lea64RM v219:def [v216+-*1+12 x0 f0 m0 c-]
  Cmp64RR v219:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+8 x0 f0 m0 c-] v218:use
  Lea64RM v220:def [v216+-*1+20 x0 f0 m0 c-]
  Cmp64RR v220:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+16 x0 f0 m0 c-] v0:use
  Lea64RM v221:def [v216+-*1+24 x0 f0 m0 c-]
  Cmp64RR v221:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+20 x0 f0 m0 c-] v0:use
  Lea64RM v222:def [v216+-*1+28 x0 f0 m0 c-]
  Cmp64RR v222:use v212:use
  trap-if #7 #28
  Mov32MR [v210+v215*1+24 x0 f0 m0 c-] v0:use
  Jmp L22
B22:
  Mov64RM v232:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v233:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v233+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v233+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v233+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v233+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v234:def #548
  Mov32RI v235:def #2
)text" R"text(  Mov32RI v236:def #0
  Mov64RR v237:def p0.15:use
  Mov64RR v238:def p0.14:use
  call-stub #26 v237:use v238:use v234:use v235:use v236:use #0 ? v239:def v240:def
  Test64RR v239:use v239:use
  trap-if-pending #5
  Mov64RM v241:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v242:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v243:def [v242+-*1+24 x0 f0 m0 c-]
  Lea64RM v244:def [v243+-*1+24 x0 f0 m0 c-]
  Cmp64RM v244:use [v242+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v245:def
  Movzx32R8 v246:def v245:use
  Mov64RM v247:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v247:use #1
  Setcc8R #3 v248:def
  Movzx32R8 v249:def v248:use
  Mov64RM v250:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v251:def [v250+-*1+7 x0 f0 m0 c-]
  Test32RR v251:use v251:use
  Setcc8R #4 v252:def
  Movzx32R8 v253:def v252:use
  And32RR v246:usedef v249:use
  And32RR v246:usedef v253:use
  Mov64RR v254:def v243:use
  Shl64RI8 v254:usedef #32
  Or64RI v254:usedef #1796
  Mov64RR v255:def v247:use
  Sub64RI v255:usedef #1
  Test32RR v246:use v246:use
  Cmovcc64RM #4 v254:usedef k0.0
  Cmovcc64RR #4 v244:usedef v243:use
  Cmovcc64RR #4 v255:usedef v247:use
  Mov64MR [v242+-*1+24 x0 f0 m0 c-] v244:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v255:use
  compare-branch #70 #4 v254:use v254:use L23 L24
B23:
  Mov32RI v265:def #540
  Mov32RI v266:def #0
  Mov32RI v267:def #0
  Mov64RR v268:def p0.15:use
  Mov64RR v269:def p0.14:use
  call-stub #26 v268:use v269:use v265:use v266:use v267:use #0 ? v270:def v271:def
  Test64RR v270:use v270:use
  trap-if-pending #5
  Jmp L25
B24:
  Mov64RM v256:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v257:def [v256+-*1+0 x0 f0 m0 c-]
  Mov32RM v258:def [v256+-*1+8 x0 f0 m0 c-]
  Mov64RM v259:def [v256+-*1+16 x0 f0 m0 c-]
  Mov64RM v260:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v261:def [v260+-*1+0 x0 f0 m0 c-]
  Mov64RR v262:def v254:use
  Shr64RI8 v262:usedef #32
  Mov32RR v263:def v262:use
  Sub32RR v263:usedef v258:use
  Lea64RM v264:def [v263+-*1+4 x0 f0 m0 c-]
  Cmp64RR v264:use v259:use
  trap-if #7 #28
  Mov32MR [v257+v262*1+0 x0 f0 m0 c-] v261:use
  Jmp L25
B25:
  Mov64RM v273:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v272:use #0 #0 #0 #0
constants: 0x0
register constants: 0x21b 0x0 0x0 0x21c 0x0 0x0 0x21c 0x1 0x0 0x10008 0x0 0x221 0x2 0x0 0x222 0x2 0x0 0x3 0x223 0x2 0x3 0x224 0x2 0x0 0x21c 0x0 0x0
)text" },
    { "allocations windows",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+24 x0 f0 m0 c-]
  Lea64RM v5:def [v4+-*1+24 x0 f0 m0 c-]
  Cmp64RM v5:use [v3+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v6:def
  Movzx32R8 v7:def v6:use
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v8:use #1
  Setcc8R #3 v9:def
  Movzx32R8 v10:def v9:use
  Mov64RM v11:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v12:def [v11+-*1+7 x0 f0 m0 c-]
  Test32RR v12:use v12:use
  Setcc8R #4 v13:def
  Movzx32R8 v14:def v13:use
  And32RR v7:usedef v10:use
  And32RR v7:usedef v14:use
  Mov64RR v15:def v4:use
  Shl64RI8 v15:usedef #32
  Or64RI v15:usedef #1796
  Mov64RR v16:def v8:use
  Sub64RI v16:usedef #1
  Test32RR v7:use v7:use
  Cmovcc64RM #4 v15:usedef k0.0
  Cmovcc64RR #4 v5:usedef v4:use
  Cmovcc64RR #4 v16:usedef v8:use
  Mov64MR [v3+-*1+24 x0 f0 m0 c-] v5:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v16:use
  compare-branch #70 #4 v15:use v15:use L2 L3
B2:
  Mov64RM v26:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v26+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v26+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v26+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v26+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v26+-*1+16 x0 f0 m0 c-] v1:use
  Mov32RI v27:def #539
  Mov32RI v28:def #0
  Mov32RI v29:def #0
  Mov64RR v30:def p0.15:use
  Mov64RR v31:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v28:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v29:use
  Lea64RM v32:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v32:use v30:use v31:use v27:use ? #0
  Mov64RM v33:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v34:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v33:use v33:use
  trap-if-pending #5
  Jmp L4
B3:
  Mov64RM v17:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+0 x0 f0 m0 c-]
  Mov32RM v19:def [v17+-*1+8 x0 f0 m0 c-]
  Mov64RM v20:def [v17+-*1+16 x0 f0 m0 c-]
  Mov64RR v21:def v15:use
  Shr64RI8 v21:usedef #32
  Mov32RR v22:def v21:use
  Sub32RR v22:usedef v19:use
  Lea64RM v23:def [v22+-*1+24 x0 f0 m0 c-]
  Cmp64RR v23:use v20:use
  trap-if #7 #28
  Mov64MR [v18+v21*1+16 x0 f0 m0 c-] v1:use
  Mov32MR [v18+v21*1+8 x0 f0 m0 c-] v0:use
  Mov64RM v24:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v25:def [v24+-*1+0 x0 f0 m0 c-]
  Mov32MR [v18+v21*1+0 x0 f0 m0 c-] v25:use
  Jmp L4
B4:
  Mov64RM v36:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v37:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v38:def [v37+-*1+24 x0 f0 m0 c-]
  Lea64RM v39:def [v38+-*1+24 x0 f0 m0 c-]
  Cmp64RM v39:use [v37+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v40:def
  Movzx32R8 v41:def v40:use
  Mov64RM v42:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v42:use #1
  Setcc8R #3 v43:def
  Movzx32R8 v44:def v43:use
  Mov64RM v45:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v46:def [v45+-*1+7 x0 f0 m0 c-]
  Test32RR v46:use v46:use
  Setcc8R #4 v47:def
  Movzx32R8 v48:def v47:use
  And32RR v41:usedef v44:use
  And32RR v41:usedef v48:use
  Mov64RR v49:def v38:use
  Shl64RI8 v49:usedef #32
  Or64RI v49:usedef #1796
  Mov64RR v50:def v42:use
  Sub64RI v50:usedef #1
  Test32RR v41:use v41:use
  Cmovcc64RM #4 v49:usedef k0.0
  Cmovcc64RR #4 v39:usedef v38:use
  Cmovcc64RR #4 v50:usedef v42:use
  Mov64MR [v37+-*1+24 x0 f0 m0 c-] v39:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v50:use
  compare-branch #70 #4 v49:use v49:use L5 L6
B5:
  Mov32RI v60:def #540
  Mov32RI v61:def #0
  Mov32RI v62:def #0
  Mov64RR v63:def p0.15:use
  Mov64RR v64:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v61:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v62:use
  Lea64RM v65:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v65:use v63:use v64:use v60:use ? #0
  Mov64RM v66:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v67:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v66:use v66:use
  trap-if-pending #5
  Jmp L7
B6:
  Mov64RM v51:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v52:def [v51+-*1+0 x0 f0 m0 c-]
  Mov32RM v53:def [v51+-*1+8 x0 f0 m0 c-]
  Mov64RM v54:def [v51+-*1+16 x0 f0 m0 c-]
  Mov64RM v55:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v56:def [v55+-*1+0 x0 f0 m0 c-]
  Mov64RR v57:def v49:use
  Shr64RI8 v57:usedef #32
  Mov32RR v58:def v57:use
  Sub32RR v58:usedef v53:use
  Lea64RM v59:def [v58+-*1+4 x0 f0 m0 c-]
  Cmp64RR v59:use v54:use
  trap-if #7 #28
  Mov32MR [v52+v57*1+0 x0 f0 m0 c-] v56:use
  Jmp L7
B7:
  Mov64RM v69:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v70:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v71:def [v70+-*1+24 x0 f0 m0 c-]
  Lea64RM v72:def [v71+-*1+8 x0 f0 m0 c-]
  Cmp64RM v72:use [v70+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v73:def
  Movzx32R8 v74:def v73:use
  Mov64RM v75:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v75:use #1
  Setcc8R #3 v76:def
  Movzx32R8 v77:def v76:use
  Mov64RM v78:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v79:def [v78+-*1+7 x0 f0 m0 c-]
  Test32RR v79:use v79:use
  Setcc8R #4 v80:def
  Movzx32R8 v81:def v80:use
  And32RR v74:usedef v77:use
  And32RR v74:usedef v81:use
  Mov64RR v82:def v71:use
  Shl64RI8 v82:usedef #32
  Or64RI v82:usedef #1796
  Mov64RR v83:def v75:use
  Sub64RI v83:usedef #1
  Test32RR v74:use v74:use
  Cmovcc64RM #4 v82:usedef k0.0
  Cmovcc64RR #4 v72:usedef v71:use
  Cmovcc64RR #4 v83:usedef v75:use
  Mov64MR [v70+-*1+24 x0 f0 m0 c-] v72:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v83:use
  compare-branch #70 #4 v82:use v82:use L8 L9
B8:
  Mov32RI v93:def #540
  Mov32RI v94:def #1
  Mov32RI v95:def #0
  Mov64RR v96:def p0.15:use
  Mov64RR v97:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v94:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v95:use
  Lea64RM v98:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v98:use v96:use v97:use v93:use ? #0
  Mov64RM v99:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v100:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v99:use v99:use
  trap-if-pending #5
  Jmp L10
B9:
  Mov64RM v84:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v85:def [v84+-*1+0 x0 f0 m0 c-]
  Mov32RM v86:def [v84+-*1+8 x0 f0 m0 c-]
  Mov64RM v87:def [v84+-*1+16 x0 f0 m0 c-]
  Mov64RM v88:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v89:def [v88+-*1+4 x0 f0 m0 c-]
  Mov64RR v90:def v82:use
  Shr64RI8 v90:usedef #32
  Mov32RR v91:def v90:use
  Sub32RR v91:usedef v86:use
  Lea64RM v92:def [v91+-*1+4 x0 f0 m0 c-]
  Cmp64RR v92:use v87:use
  trap-if #7 #28
  Mov32MR [v85+v90*1+0 x0 f0 m0 c-] v89:use
  Jmp L10
B10:
  Mov64RM v102:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v103:def v0:use
  Mov64RR v104:def v103:use
  Shl64RI8 v104:usedef #2
  Lea64RM v105:def [v104+-*1+23 x0 f0 m0 c-]
  Mov64RR v106:def v105:use
  And64RI8 v106:usedef #-8
  Mov32RI v107:def #65544
  Mov64RR v108:def v106:use
  Mov64RR v109:def v107:use
  Cmp32RI8 v0:use #64
  Cmovcc64RR #7 v108:usedef v109:use
  Mov64RM v110:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v111:def [v110+-*1+24 x0 f0 m0 c-]
  Mov64RR v112:def v111:use
  Add64RR v112:usedef v108:use
  Mov64RR v113:def v108:use
  Add64RI v113:usedef #63
  Shr64RI8 v113:usedef #6
  Cmp64RM v112:use [v110+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v114:def
  Movzx32R8 v115:def v114:use
  Mov64RM v116:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v116:use v113:use
  Setcc8R #3 v117:def
  Movzx32R8 v118:def v117:use
  Mov64RM v119:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v120:def [v119+-*1+7 x0 f0 m0 c-]
  Test32RR v120:use v120:use
  Setcc8R #4 v121:def
  Movzx32R8 v122:def v121:use
  And32RR v115:usedef v118:use
  And32RR v115:usedef v122:use
  Mov64RR v123:def v111:use
  Shl64RI8 v123:usedef #32
  Or64RI v123:usedef #1797
  Mov64RR v124:def v116:use
  Sub64RR v124:usedef v113:use
  Test32RR v115:use v115:use
  Cmovcc64RM #4 v123:usedef k0.0
  Cmovcc64RR #4 v112:usedef v111:use
  Cmovcc64RR #4 v124:usedef v116:use
  Mov64MR [v110+-*1+24 x0 f0 m0 c-] v112:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v124:use
  compare-branch #70 #4 v123:use v123:use L11 L12
B11:
  Mov64RM v149:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v149+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v149+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v149+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v149+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v149+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v149+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v150:def #545
  Mov32RI v151:def #2
  Mov32RI v152:def #0
  Mov64RR v153:def p0.15:use
  Mov64RR v154:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v151:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v152:use
  Lea64RM v155:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v155:use v153:use v154:use v150:use ? #0
  Mov64RM v156:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v157:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v156:use v156:use
  trap-if-pending #5
  Jmp L16
B12:
  Mov64RM v125:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v126:def [v125+-*1+0 x0 f0 m0 c-]
  Mov32RM v127:def [v125+-*1+8 x0 f0 m0 c-]
  Mov64RM v128:def [v125+-*1+16 x0 f0 m0 c-]
  Mov64RM v129:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v130:def [v129+-*1+8 x0 f0 m0 c-]
  Mov64RR v131:def v123:use
  Shr64RI8 v131:usedef #32
  Mov32RR v132:def v131:use
  Sub32RR v132:usedef v127:use
  Lea64RM v133:def [v132+-*1+4 x0 f0 m0 c-]
  Cmp64RR v133:use v128:use
  trap-if #7 #28
  Mov32MR [v126+v131*1+0 x0 f0 m0 c-] v130:use
  Lea64RM v134:def [v132+-*1+12 x0 f0 m0 c-]
  Cmp64RR v134:use v128:use
  trap-if #7 #28
  Mov32MR [v126+v131*1+8 x0 f0 m0 c-] v0:use
  Mov32RI v135:def #0
  Jmp L13
B13:
  compare-branch #57 #2 v136:use v0:use L14 L15
B14:
  Mov64RM v137:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v138:def [v137+-*1+0 x0 f0 m0 c-]
  Mov32RM v139:def [v137+-*1+8 x0 f0 m0 c-]
  Mov64RM v140:def [v137+-*1+16 x0 f0 m0 c-]
  Mov64RR v141:def v123:use
  Shr64RI8 v141:usedef #32
  Mov32RR v142:def v141:use
  Sub32RR v142:usedef v139:use
  Lea64RM v143:def [v142+-*1+16 x0 f0 m0 c-]
  Cmp64RR v143:use v140:use
  trap-if #7 #28
  Mov32RM v144:def [v138+v141*1+8 x0 f0 m0 c-]
  Mov32RR v145:def v136:use
  Cmp32RR v145:use v144:use
  trap-if #3 #23
  Cmovcc64RM #3 v145:usedef k0.0
  Lea64RM v146:def [v142+v145*4+20 x0 f0 m0 c-]
  Cmp64RR v146:use v140:use
  trap-if #7 #28
  Lea64RM v147:def [v138+v145*4+0 x0 f0 m0 c-]
  Mov32MR [v147+v141*1+16 x0 f0 m0 c-] v0:use
  Lea32RM v148:def [v136+-*1+1 x0 f0 m0 c-]
  Jmp L13
B15:
  Jmp L16
B16:
  Mov64RM v159:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v160:def v0:use
  Mov64RR v161:def v160:use
  Shl64RI8 v161:usedef #2
  Lea64RM v162:def [v161+-*1+23 x0 f0 m0 c-]
  Mov64RR v163:def v162:use
  And64RI8 v163:usedef #-8
  Mov64RM v164:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v165:def [v164+-*1+24 x0 f0 m0 c-]
  Mov64RR v166:def v165:use
  Add64RR v166:usedef v163:use
  Mov64RR v167:def v163:use
  Add64RI v167:usedef #63
  Shr64RI8 v167:usedef #6
  Cmp64RM v166:use [v164+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v168:def
  Movzx32R8 v169:def v168:use
  Mov64RM v170:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v170:use v167:use
  Setcc8R #3 v171:def
  Movzx32R8 v172:def v171:use
  Mov64RM v173:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v174:def [v173+-*1+7 x0 f0 m0 c-]
  Test32RR v174:use v174:use
  Setcc8R #4 v175:def
  Movzx32R8 v176:def v175:use
  And32RR v169:usedef v172:use
  And32RR v169:usedef v176:use
  Mov64RR v177:def v165:use
  Shl64RI8 v177:usedef #32
  Or64RI v177:usedef #1797
  Mov64RR v178:def v170:use
  Sub64RR v178:usedef v167:use
  Test32RR v169:use v169:use
  Cmovcc64RM #4 v177:usedef k0.0
  Cmovcc64RR #4 v166:usedef v165:use
  Cmovcc64RR #4 v178:usedef v170:use
  Mov64MR [v164+-*1+24 x0 f0 m0 c-] v166:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v178:use
  compare-branch #70 #4 v177:use v177:use L17 L18
B17:
  Mov64RM v189:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v189+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v189+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v189+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v190:def #546
  Mov32RI v191:def #2
  Mov32RI v192:def #0
  Mov64RR v193:def p0.15:use
  Mov64RR v194:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v191:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v192:use
  Lea64RM v195:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v195:use v193:use v194:use v190:use ? #0
  Mov64RM v196:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v197:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v196:use v196:use
  trap-if-pending #5
  Jmp L19
B18:
  Mov64RM v179:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v180:def [v179+-*1+0 x0 f0 m0 c-]
  Mov32RM v181:def [v179+-*1+8 x0 f0 m0 c-]
  Mov64RM v182:def [v179+-*1+16 x0 f0 m0 c-]
  Mov64RM v183:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v184:def [v183+-*1+8 x0 f0 m0 c-]
  Mov64RR v185:def v177:use
  Shr64RI8 v185:usedef #32
  Mov32RR v186:def v185:use
  Sub32RR v186:usedef v181:use
  Lea64RM v187:def [v186+-*1+4 x0 f0 m0 c-]
  Cmp64RR v187:use v182:use
  trap-if #7 #28
  Mov32MR [v180+v185*1+0 x0 f0 m0 c-] v184:use
  Lea64RM v188:def [v186+-*1+12 x0 f0 m0 c-]
  Cmp64RR v188:use v182:use
  trap-if #7 #28
  Mov32MR [v180+v185*1+8 x0 f0 m0 c-] v0:use
  Jmp L19
B19:
  Mov64RM v199:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v200:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v201:def [v200+-*1+24 x0 f0 m0 c-]
  Lea64RM v202:def [v201+-*1+32 x0 f0 m0 c-]
  Cmp64RM v202:use [v200+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v203:def
  Movzx32R8 v204:def v203:use
  Mov64RM v205:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v205:use #1
  Setcc8R #3 v206:def
  Movzx32R8 v207:def v206:use
  Mov64RM v208:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v209:def [v208+-*1+7 x0 f0 m0 c-]
  Test32RR v209:use v209:use
  Setcc8R #4 v210:def
  Movzx32R8 v211:def v210:use
  And32RR v204:usedef v207:use
  And32RR v204:usedef v211:use
  Mov64RR v212:def v201:use
  Shl64RI8 v212:usedef #32
  Or64RI v212:usedef #1797
  Mov64RR v213:def v205:use
  Sub64RI v213:usedef #1
  Test32RR v204:use v204:use
  Cmovcc64RM #4 v212:usedef k0.0
  Cmovcc64RR #4 v202:usedef v201:use
  Cmovcc64RR #4 v213:usedef v205:use
  Mov64MR [v200+-*1+24 x0 f0 m0 c-] v202:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v213:use
  compare-branch #70 #4 v212:use v212:use L20 L21
B20:
  Mov64RM v228:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v228+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v228+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v228+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v228+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v228+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v228+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v228+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v228+-*1+40 x0 f0 m0 c-] #0
  Mov32MR [v228+-*1+32 x0 f0 m0 c-] v0:use
  Mov32RI v229:def #547
  Mov32RI v230:def #2
  Mov32RI v231:def #3
  Mov64RR v232:def p0.15:use
  Mov64RR v233:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v230:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v231:use
  Lea64RM v234:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v234:use v232:use v233:use v229:use ? #0
  Mov64RM v235:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v236:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v235:use v235:use
  trap-if-pending #5
  Jmp L22
B21:
  Mov64RM v214:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v215:def [v214+-*1+0 x0 f0 m0 c-]
  Mov32RM v216:def [v214+-*1+8 x0 f0 m0 c-]
  Mov64RM v217:def [v214+-*1+16 x0 f0 m0 c-]
  Mov64RM v218:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v219:def [v218+-*1+8 x0 f0 m0 c-]
  Mov64RR v220:def v212:use
)text" R"text(  Shr64RI8 v220:usedef #32
  Mov32RR v221:def v220:use
  Sub32RR v221:usedef v216:use
  Lea64RM v222:def [v221+-*1+4 x0 f0 m0 c-]
  Cmp64RR v222:use v217:use
  trap-if #7 #28
  Mov32MR [v215+v220*1+0 x0 f0 m0 c-] v219:use
  Mov32RI v223:def #3
  Lea64RM v224:def [v221+-*1+12 x0 f0 m0 c-]
  Cmp64RR v224:use v217:use
  trap-if #7 #28
  Mov32MR [v215+v220*1+8 x0 f0 m0 c-] v223:use
  Lea64RM v225:def [v221+-*1+20 x0 f0 m0 c-]
  Cmp64RR v225:use v217:use
  trap-if #7 #28
  Mov32MR [v215+v220*1+16 x0 f0 m0 c-] v0:use
  Lea64RM v226:def [v221+-*1+24 x0 f0 m0 c-]
  Cmp64RR v226:use v217:use
  trap-if #7 #28
  Mov32MR [v215+v220*1+20 x0 f0 m0 c-] v0:use
  Lea64RM v227:def [v221+-*1+28 x0 f0 m0 c-]
  Cmp64RR v227:use v217:use
  trap-if #7 #28
  Mov32MR [v215+v220*1+24 x0 f0 m0 c-] v0:use
  Jmp L22
B22:
  Mov64RM v238:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v239:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v239+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v239+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v239+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v239+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v239+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v239+-*1+16 x0 f0 m0 c-] v0:use
  Mov32RI v240:def #548
  Mov32RI v241:def #2
  Mov32RI v242:def #0
  Mov64RR v243:def p0.15:use
  Mov64RR v244:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v241:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v242:use
  Lea64RM v245:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v245:use v243:use v244:use v240:use ? #0
  Mov64RM v246:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v247:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v246:use v246:use
  trap-if-pending #5
  Mov64RM v248:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v249:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v250:def [v249+-*1+24 x0 f0 m0 c-]
  Lea64RM v251:def [v250+-*1+24 x0 f0 m0 c-]
  Cmp64RM v251:use [v249+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v252:def
  Movzx32R8 v253:def v252:use
  Mov64RM v254:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v254:use #1
  Setcc8R #3 v255:def
  Movzx32R8 v256:def v255:use
  Mov64RM v257:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v258:def [v257+-*1+7 x0 f0 m0 c-]
  Test32RR v258:use v258:use
  Setcc8R #4 v259:def
  Movzx32R8 v260:def v259:use
  And32RR v253:usedef v256:use
  And32RR v253:usedef v260:use
  Mov64RR v261:def v250:use
  Shl64RI8 v261:usedef #32
  Or64RI v261:usedef #1796
  Mov64RR v262:def v254:use
  Sub64RI v262:usedef #1
  Test32RR v253:use v253:use
  Cmovcc64RM #4 v261:usedef k0.0
  Cmovcc64RR #4 v251:usedef v250:use
  Cmovcc64RR #4 v262:usedef v254:use
  Mov64MR [v249+-*1+24 x0 f0 m0 c-] v251:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v262:use
  compare-branch #70 #4 v261:use v261:use L23 L24
B23:
  Mov32RI v272:def #540
  Mov32RI v273:def #0
  Mov32RI v274:def #0
  Mov64RR v275:def p0.15:use
  Mov64RR v276:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v273:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v274:use
  Lea64RM v277:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #26 v277:use v275:use v276:use v272:use ? #0
  Mov64RM v278:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v279:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v278:use v278:use
  trap-if-pending #5
  Jmp L25
B24:
  Mov64RM v263:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v264:def [v263+-*1+0 x0 f0 m0 c-]
  Mov32RM v265:def [v263+-*1+8 x0 f0 m0 c-]
  Mov64RM v266:def [v263+-*1+16 x0 f0 m0 c-]
  Mov64RM v267:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v268:def [v267+-*1+0 x0 f0 m0 c-]
  Mov64RR v269:def v261:use
  Shr64RI8 v269:usedef #32
  Mov32RR v270:def v269:use
  Sub32RR v270:usedef v265:use
  Lea64RM v271:def [v270+-*1+4 x0 f0 m0 c-]
  Cmp64RR v271:use v266:use
  trap-if #7 #28
  Mov32MR [v264+v269*1+0 x0 f0 m0 c-] v268:use
  Jmp L25
B25:
  Mov64RM v281:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v280:use #0 #0 #0 #0
constants: 0x0
register constants: 0x21b 0x0 0x0 0x21c 0x0 0x0 0x21c 0x1 0x0 0x10008 0x0 0x221 0x2 0x0 0x222 0x2 0x0 0x3 0x223 0x2 0x3 0x224 0x2 0x0 0x21c 0x0 0x0
)text" },
    { "casts on",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov32RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v4+-*1+16 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R8 v10:def v0:use
  Lea64RM v11:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v13:def [v10+-*1+-4 x0 f0 m0 c-]
  Mov64RR v14:def v0:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v6:use
  Lea64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v5+v14*1+0 x0 f0 m0 c-]
  Cmp32RI8 v13:use #1
  Cmovcc64RR #7 v12:usedef v11:use
  Cmovcc64RM #7 v16:usedef k0.0
  Cmp64RR v16:use v7:use
  trap-if #7 #28
  Cmp32RI8 v13:use #1
  Setcc8R #6 v17:def
  Movzx32R8 v18:def v17:use
  Mov32RM v19:def [v12+-*1+0 x0 f0 m0 c-]
  Mov64RM v20:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v19:usedef #4
  Lea64RM v21:def [v20+v19*1+0 x0 f0 m0 c-]
  Mov32RM v22:def [v21+-*1+8 x0 f0 m0 c-]
  Mov64RM v23:def [v21+-*1+0 x0 f0 m0 c-]
  Mov32RI v24:def #0
  Cmp32RI v22:use #0
  Setcc8R #3 v25:def
  Movzx32R8 v26:def v25:use
  Cmovcc64RM #2 v24:usedef k0.0
  Mov32RM v27:def [v23+v24*4+0 x0 f0 m0 c-]
  Cmp32RR v27:use v9:use
  Setcc8R #4 v28:def
  Movzx32R8 v29:def v28:use
  And32RR v26:usedef v29:use
  And32RR v26:usedef v18:use
  Mov64RM v30:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v31:def [v30+-*1+4 x0 f0 m0 c-]
  Movzx32R8 v32:def v0:use
  Lea64RM v33:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v35:def [v32+-*1+-4 x0 f0 m0 c-]
  Mov64RR v36:def v0:use
  Shr64RI8 v36:usedef #32
  Mov32RR v37:def v36:use
  Sub32RR v37:usedef v6:use
  Lea64RM v38:def [v37+-*1+8 x0 f0 m0 c-]
  Lea64RM v34:def [v5+v36*1+0 x0 f0 m0 c-]
  Cmp32RI8 v35:use #1
  Cmovcc64RR #7 v34:usedef v33:use
  Cmovcc64RM #7 v38:usedef k0.0
  Cmp64RR v38:use v7:use
  trap-if #7 #28
  Cmp32RI8 v35:use #1
  Setcc8R #6 v39:def
  Movzx32R8 v40:def v39:use
  Mov32RM v41:def [v34+-*1+0 x0 f0 m0 c-]
  Mov64RM v42:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v41:usedef #4
  Lea64RM v43:def [v42+v41*1+0 x0 f0 m0 c-]
  Mov32RM v44:def [v43+-*1+8 x0 f0 m0 c-]
  Mov64RM v45:def [v43+-*1+0 x0 f0 m0 c-]
  Mov32RI v46:def #1
  Cmp32RI v44:use #1
  Setcc8R #3 v47:def
  Movzx32R8 v48:def v47:use
  Cmovcc64RM #2 v46:usedef k0.0
  Mov32RM v49:def [v45+v46*4+0 x0 f0 m0 c-]
  Cmp32RR v49:use v31:use
  Setcc8R #4 v50:def
  Movzx32R8 v51:def v50:use
  And32RR v48:usedef v51:use
  And32RR v48:usedef v40:use
  Test8RR v0:use v0:use
  Setcc8R #4 v52:def
  Movzx32R8 v53:def v52:use
  Or32RR v48:usedef v53:use
  Movzx32R8 v54:def v0:use
  Mov32RI v55:def #65
  Shr32RCl v55:usedef v54:use
  And32RI8 v55:usedef #1
  Movzx32R8 v56:def v0:use
  Mov32RI v57:def #112
  Shr32RCl v57:usedef v56:use
  And32RI8 v57:usedef #1
  Movzx32R8 v58:def v0:use
  Mov32RI v59:def #17
  Shr32RCl v59:usedef v58:use
  And32RI8 v59:usedef #1
  Movzx32R8 v60:def v2:use
  Mov32RI v61:def #32
  Shr32RCl v61:usedef v60:use
  And32RI8 v61:usedef #1
  Mov64RM v62:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v63:def [v62+-*1+12 x0 f0 m0 c-]
  Movzx32R8 v64:def v2:use
  Lea64RM v65:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v67:def [v64+-*1+-4 x0 f0 m0 c-]
  Mov64RR v68:def v2:use
  Shr64RI8 v68:usedef #32
  Mov32RR v69:def v68:use
  Sub32RR v69:usedef v6:use
  Lea64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Lea64RM v66:def [v5+v68*1+0 x0 f0 m0 c-]
  Cmp32RI8 v67:use #1
  Cmovcc64RR #7 v66:usedef v65:use
  Cmovcc64RM #7 v70:usedef k0.0
  Cmp64RR v70:use v7:use
  trap-if #7 #28
  Cmp32RI8 v67:use #1
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Mov32RM v73:def [v66+-*1+0 x0 f0 m0 c-]
  Mov64RM v74:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v73:usedef #4
  Lea64RM v75:def [v74+v73*1+0 x0 f0 m0 c-]
  Mov32RM v76:def [v75+-*1+8 x0 f0 m0 c-]
  Mov64RM v77:def [v75+-*1+0 x0 f0 m0 c-]
  Mov32RI v78:def #0
  Cmp32RI v76:use #0
  Setcc8R #3 v79:def
  Movzx32R8 v80:def v79:use
  Cmovcc64RM #2 v78:usedef k0.0
  Mov32RM v81:def [v77+v78*4+0 x0 f0 m0 c-]
  Cmp32RR v81:use v63:use
  Setcc8R #4 v82:def
  Movzx32R8 v83:def v82:use
  And32RR v80:usedef v83:use
  And32RR v80:usedef v72:use
  Mov64RM v84:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v85:def [v84+-*1+8 x0 f0 m0 c-]
  Mov64RM v86:def [p0.15+-*1+56 x0 f0 m0 c-]
  Movzx32R8 v87:def v1:use
  Lea64RM v88:def [v4+-*1+48 x0 f0 m0 c-]
  Mov64RR v90:def v1:use
  Shr64RI8 v90:usedef #32
  Lea64RM v91:def [-+v90*4+0 x0 f0 m0 c-]
  Lea64RM v92:def [v86+v91*8+0 x0 f0 m0 c-]
  Cmp32RM v90:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v92:usedef k0.0
  Movzx32R8 v93:def v1:use
  Cmp32RI8 v93:use #1
  Cmovcc64RM #5 v92:usedef k0.0
  Lea64RM v89:def [v92+-*1+16 x0 f0 m0 c-]
  Test64RR v92:use v92:use
  Cmovcc64RR #4 v89:usedef v88:use
  Cmp32RI8 v87:use #1
  Setcc8R #4 v94:def
  Movzx32R8 v95:def v94:use
  Mov32RM v96:def [v89+-*1+0 x0 f0 m0 c-]
  Mov64RM v97:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v96:usedef #4
  Lea64RM v98:def [v97+v96*1+0 x0 f0 m0 c-]
  Mov32RM v99:def [v98+-*1+8 x0 f0 m0 c-]
  Mov64RM v100:def [v98+-*1+0 x0 f0 m0 c-]
  Mov32RI v101:def #0
  Cmp32RI v99:use #0
  Setcc8R #3 v102:def
  Movzx32R8 v103:def v102:use
  Cmovcc64RM #2 v101:usedef k0.0
  Mov32RM v104:def [v100+v101*4+0 x0 f0 m0 c-]
  Cmp32RR v104:use v85:use
  Setcc8R #4 v105:def
  Movzx32R8 v106:def v105:use
  And32RR v103:usedef v106:use
  And32RR v103:usedef v95:use
  Mov64RM v107:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v108:def [v107+-*1+8 x0 f0 m0 c-]
  Mov64RM v109:def [p0.15+-*1+56 x0 f0 m0 c-]
  Movzx32R8 v110:def v1:use
  Lea64RM v111:def [v4+-*1+48 x0 f0 m0 c-]
  Mov64RR v113:def v1:use
  Shr64RI8 v113:usedef #32
  Lea64RM v114:def [-+v113*4+0 x0 f0 m0 c-]
  Lea64RM v115:def [v109+v114*8+0 x0 f0 m0 c-]
  Cmp32RM v113:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v115:usedef k0.0
  Movzx32R8 v116:def v1:use
  Cmp32RI8 v116:use #1
  Cmovcc64RM #5 v115:usedef k0.0
  Lea64RM v112:def [v115+-*1+16 x0 f0 m0 c-]
  Test64RR v115:use v115:use
  Cmovcc64RR #4 v112:usedef v111:use
  Cmp32RI8 v110:use #1
  Setcc8R #4 v117:def
  Movzx32R8 v118:def v117:use
  Mov32RM v119:def [v112+-*1+0 x0 f0 m0 c-]
  Mov64RM v120:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v119:usedef #4
  Lea64RM v121:def [v120+v119*1+0 x0 f0 m0 c-]
  Mov32RM v122:def [v121+-*1+8 x0 f0 m0 c-]
  Mov64RM v123:def [v121+-*1+0 x0 f0 m0 c-]
  Mov32RI v124:def #0
  Cmp32RI v122:use #0
  Setcc8R #3 v125:def
  Movzx32R8 v126:def v125:use
  Cmovcc64RM #2 v124:usedef k0.0
  Mov32RM v127:def [v123+v124*4+0 x0 f0 m0 c-]
  Cmp32RR v127:use v108:use
  Setcc8R #4 v128:def
  Movzx32R8 v129:def v128:use
  And32RR v126:usedef v129:use
  And32RR v126:usedef v118:use
  Test8RR v1:use v1:use
  Setcc8R #4 v130:def
  Movzx32R8 v131:def v130:use
  Or32RR v126:usedef v131:use
  Movzx32R8 v132:def v0:use
  Mov32RI v133:def #0
  Shr32RCl v133:usedef v132:use
  And32RI8 v133:usedef #1
  Mov64RM v134:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v135:def [v134+-*1+0 x0 f0 m0 c-]
  Movzx32R8 v136:def v0:use
  Lea64RM v137:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v139:def [v136+-*1+-4 x0 f0 m0 c-]
  Mov64RR v140:def v0:use
  Shr64RI8 v140:usedef #32
  Mov32RR v141:def v140:use
  Sub32RR v141:usedef v6:use
  Lea64RM v142:def [v141+-*1+8 x0 f0 m0 c-]
  Lea64RM v138:def [v5+v140*1+0 x0 f0 m0 c-]
  Cmp32RI8 v139:use #1
  Cmovcc64RR #7 v138:usedef v137:use
  Cmovcc64RM #7 v142:usedef k0.0
  Cmp64RR v142:use v7:use
  trap-if #7 #28
  Cmp32RI8 v139:use #1
  Setcc8R #6 v143:def
  Movzx32R8 v144:def v143:use
  Mov32RM v145:def [v138+-*1+0 x0 f0 m0 c-]
  Mov64RM v146:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v145:usedef #4
  Lea64RM v147:def [v146+v145*1+0 x0 f0 m0 c-]
  Mov32RM v148:def [v147+-*1+8 x0 f0 m0 c-]
  Mov64RM v149:def [v147+-*1+0 x0 f0 m0 c-]
  Mov32RI v150:def #0
  Cmp32RI v148:use #0
  Setcc8R #3 v151:def
  Movzx32R8 v152:def v151:use
  Cmovcc64RM #2 v150:usedef k0.0
  Mov32RM v153:def [v149+v150*4+0 x0 f0 m0 c-]
  Cmp32RR v153:use v135:use
  Setcc8R #4 v154:def
  Movzx32R8 v155:def v154:use
  And32RR v152:usedef v155:use
  And32RR v152:usedef v144:use
  Test8RR v0:use v0:use
  Setcc8R #4 v156:def
  Movzx32R8 v157:def v156:use
  Or32RR v152:usedef v157:use
  Test32RR v152:use v152:use
  trap-if #4 #22
  Movzx32R8 v158:def v0:use
  Mov32RI v159:def #126
  Shr32RCl v159:usedef v158:use
  And32RI8 v159:usedef #1
  return v159:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "casts off",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov32RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v4+-*1+16 x0 f0 m0 c-]
  Mov64RM v8:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Movzx32R8 v10:def v0:use
  Lea64RM v11:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v13:def [v10+-*1+-4 x0 f0 m0 c-]
  Mov64RR v14:def v0:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v6:use
  Lea64RM v16:def [v15+-*1+8 x0 f0 m0 c-]
  Lea64RM v12:def [v5+v14*1+0 x0 f0 m0 c-]
  Cmp32RI8 v13:use #1
  Cmovcc64RR #7 v12:usedef v11:use
  Cmovcc64RM #7 v16:usedef k0.0
  Cmp64RR v16:use v7:use
  trap-if #7 #28
  Cmp32RI8 v13:use #1
  Setcc8R #6 v17:def
  Movzx32R8 v18:def v17:use
  Mov32RM v19:def [v12+-*1+0 x0 f0 m0 c-]
  Mov64RM v20:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v19:usedef #4
  Lea64RM v21:def [v20+v19*1+0 x0 f0 m0 c-]
  Mov32RM v22:def [v21+-*1+8 x0 f0 m0 c-]
  Mov64RM v23:def [v21+-*1+0 x0 f0 m0 c-]
  Mov32RI v24:def #0
  Cmp32RI v22:use #0
  Setcc8R #3 v25:def
  Movzx32R8 v26:def v25:use
  Cmovcc64RM #2 v24:usedef k0.0
  Mov32RM v27:def [v23+v24*4+0 x0 f0 m0 c-]
  Cmp32RR v27:use v9:use
  Setcc8R #4 v28:def
  Movzx32R8 v29:def v28:use
  And32RR v26:usedef v29:use
  And32RR v26:usedef v18:use
  Mov64RM v30:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v31:def [v30+-*1+4 x0 f0 m0 c-]
  Movzx32R8 v32:def v0:use
  Lea64RM v33:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v35:def [v32+-*1+-4 x0 f0 m0 c-]
  Mov64RR v36:def v0:use
  Shr64RI8 v36:usedef #32
  Mov32RR v37:def v36:use
  Sub32RR v37:usedef v6:use
  Lea64RM v38:def [v37+-*1+8 x0 f0 m0 c-]
  Lea64RM v34:def [v5+v36*1+0 x0 f0 m0 c-]
  Cmp32RI8 v35:use #1
  Cmovcc64RR #7 v34:usedef v33:use
  Cmovcc64RM #7 v38:usedef k0.0
  Cmp64RR v38:use v7:use
  trap-if #7 #28
  Cmp32RI8 v35:use #1
  Setcc8R #6 v39:def
  Movzx32R8 v40:def v39:use
  Mov32RM v41:def [v34+-*1+0 x0 f0 m0 c-]
  Mov64RM v42:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v41:usedef #4
  Lea64RM v43:def [v42+v41*1+0 x0 f0 m0 c-]
  Mov32RM v44:def [v43+-*1+8 x0 f0 m0 c-]
  Mov64RM v45:def [v43+-*1+0 x0 f0 m0 c-]
  Mov32RI v46:def #1
  Cmp32RI v44:use #1
  Setcc8R #3 v47:def
  Movzx32R8 v48:def v47:use
  Cmovcc64RM #2 v46:usedef k0.0
  Mov32RM v49:def [v45+v46*4+0 x0 f0 m0 c-]
  Cmp32RR v49:use v31:use
  Setcc8R #4 v50:def
  Movzx32R8 v51:def v50:use
  And32RR v48:usedef v51:use
  And32RR v48:usedef v40:use
  Test8RR v0:use v0:use
  Setcc8R #4 v52:def
  Movzx32R8 v53:def v52:use
  Or32RR v48:usedef v53:use
  Movzx32R8 v54:def v0:use
  Mov32RI v55:def #65
  Shr32RCl v55:usedef v54:use
  And32RI8 v55:usedef #1
  Movzx32R8 v56:def v0:use
  Mov32RI v57:def #112
  Shr32RCl v57:usedef v56:use
  And32RI8 v57:usedef #1
  Movzx32R8 v58:def v0:use
  Mov32RI v59:def #17
  Shr32RCl v59:usedef v58:use
  And32RI8 v59:usedef #1
  Movzx32R8 v60:def v2:use
  Mov32RI v61:def #32
  Shr32RCl v61:usedef v60:use
  And32RI8 v61:usedef #1
  Mov64RM v62:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v63:def [v62+-*1+12 x0 f0 m0 c-]
  Movzx32R8 v64:def v2:use
  Lea64RM v65:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v67:def [v64+-*1+-4 x0 f0 m0 c-]
  Mov64RR v68:def v2:use
  Shr64RI8 v68:usedef #32
  Mov32RR v69:def v68:use
  Sub32RR v69:usedef v6:use
  Lea64RM v70:def [v69+-*1+8 x0 f0 m0 c-]
  Lea64RM v66:def [v5+v68*1+0 x0 f0 m0 c-]
  Cmp32RI8 v67:use #1
  Cmovcc64RR #7 v66:usedef v65:use
  Cmovcc64RM #7 v70:usedef k0.0
  Cmp64RR v70:use v7:use
  trap-if #7 #28
  Cmp32RI8 v67:use #1
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Mov32RM v73:def [v66+-*1+0 x0 f0 m0 c-]
  Mov64RM v74:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v73:usedef #4
  Lea64RM v75:def [v74+v73*1+0 x0 f0 m0 c-]
  Mov32RM v76:def [v75+-*1+8 x0 f0 m0 c-]
  Mov64RM v77:def [v75+-*1+0 x0 f0 m0 c-]
  Mov32RI v78:def #0
  Cmp32RI v76:use #0
  Setcc8R #3 v79:def
  Movzx32R8 v80:def v79:use
  Cmovcc64RM #2 v78:usedef k0.0
  Mov32RM v81:def [v77+v78*4+0 x0 f0 m0 c-]
  Cmp32RR v81:use v63:use
  Setcc8R #4 v82:def
  Movzx32R8 v83:def v82:use
  And32RR v80:usedef v83:use
  And32RR v80:usedef v72:use
  Mov64RM v84:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v85:def [v84+-*1+8 x0 f0 m0 c-]
  Mov64RM v86:def [p0.15+-*1+56 x0 f0 m0 c-]
  Movzx32R8 v87:def v1:use
  Lea64RM v88:def [v4+-*1+48 x0 f0 m0 c-]
  Mov64RR v90:def v1:use
  Shr64RI8 v90:usedef #32
  Lea64RM v91:def [-+v90*4+0 x0 f0 m0 c-]
  Lea64RM v92:def [v86+v91*8+0 x0 f0 m0 c-]
  Movzx32R8 v93:def v1:use
  Cmp32RI8 v93:use #1
  Cmovcc64RM #5 v92:usedef k0.0
  Lea64RM v89:def [v92+-*1+16 x0 f0 m0 c-]
  Test64RR v92:use v92:use
  Cmovcc64RR #4 v89:usedef v88:use
  Cmp32RI8 v87:use #1
  Setcc8R #4 v94:def
  Movzx32R8 v95:def v94:use
  Mov32RM v96:def [v89+-*1+0 x0 f0 m0 c-]
  Mov64RM v97:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v96:usedef #4
  Lea64RM v98:def [v97+v96*1+0 x0 f0 m0 c-]
  Mov32RM v99:def [v98+-*1+8 x0 f0 m0 c-]
  Mov64RM v100:def [v98+-*1+0 x0 f0 m0 c-]
  Mov32RI v101:def #0
  Cmp32RI v99:use #0
  Setcc8R #3 v102:def
  Movzx32R8 v103:def v102:use
  Cmovcc64RM #2 v101:usedef k0.0
  Mov32RM v104:def [v100+v101*4+0 x0 f0 m0 c-]
  Cmp32RR v104:use v85:use
  Setcc8R #4 v105:def
  Movzx32R8 v106:def v105:use
  And32RR v103:usedef v106:use
  And32RR v103:usedef v95:use
  Mov64RM v107:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v108:def [v107+-*1+8 x0 f0 m0 c-]
  Mov64RM v109:def [p0.15+-*1+56 x0 f0 m0 c-]
  Movzx32R8 v110:def v1:use
  Lea64RM v111:def [v4+-*1+48 x0 f0 m0 c-]
  Mov64RR v113:def v1:use
  Shr64RI8 v113:usedef #32
  Lea64RM v114:def [-+v113*4+0 x0 f0 m0 c-]
  Lea64RM v115:def [v109+v114*8+0 x0 f0 m0 c-]
  Movzx32R8 v116:def v1:use
  Cmp32RI8 v116:use #1
  Cmovcc64RM #5 v115:usedef k0.0
  Lea64RM v112:def [v115+-*1+16 x0 f0 m0 c-]
  Test64RR v115:use v115:use
  Cmovcc64RR #4 v112:usedef v111:use
  Cmp32RI8 v110:use #1
  Setcc8R #4 v117:def
  Movzx32R8 v118:def v117:use
  Mov32RM v119:def [v112+-*1+0 x0 f0 m0 c-]
  Mov64RM v120:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v119:usedef #4
  Lea64RM v121:def [v120+v119*1+0 x0 f0 m0 c-]
  Mov32RM v122:def [v121+-*1+8 x0 f0 m0 c-]
  Mov64RM v123:def [v121+-*1+0 x0 f0 m0 c-]
  Mov32RI v124:def #0
  Cmp32RI v122:use #0
  Setcc8R #3 v125:def
  Movzx32R8 v126:def v125:use
  Cmovcc64RM #2 v124:usedef k0.0
  Mov32RM v127:def [v123+v124*4+0 x0 f0 m0 c-]
  Cmp32RR v127:use v108:use
  Setcc8R #4 v128:def
  Movzx32R8 v129:def v128:use
  And32RR v126:usedef v129:use
  And32RR v126:usedef v118:use
  Test8RR v1:use v1:use
  Setcc8R #4 v130:def
  Movzx32R8 v131:def v130:use
  Or32RR v126:usedef v131:use
  Movzx32R8 v132:def v0:use
  Mov32RI v133:def #0
  Shr32RCl v133:usedef v132:use
  And32RI8 v133:usedef #1
  Mov64RM v134:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v135:def [v134+-*1+0 x0 f0 m0 c-]
  Movzx32R8 v136:def v0:use
  Lea64RM v137:def [v4+-*1+48 x0 f0 m0 c-]
  Lea32RM v139:def [v136+-*1+-4 x0 f0 m0 c-]
  Mov64RR v140:def v0:use
  Shr64RI8 v140:usedef #32
  Mov32RR v141:def v140:use
  Sub32RR v141:usedef v6:use
  Lea64RM v142:def [v141+-*1+8 x0 f0 m0 c-]
  Lea64RM v138:def [v5+v140*1+0 x0 f0 m0 c-]
  Cmp32RI8 v139:use #1
  Cmovcc64RR #7 v138:usedef v137:use
  Cmovcc64RM #7 v142:usedef k0.0
  Cmp64RR v142:use v7:use
  trap-if #7 #28
  Cmp32RI8 v139:use #1
  Setcc8R #6 v143:def
  Movzx32R8 v144:def v143:use
  Mov32RM v145:def [v138+-*1+0 x0 f0 m0 c-]
  Mov64RM v146:def [v4+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v145:usedef #4
  Lea64RM v147:def [v146+v145*1+0 x0 f0 m0 c-]
  Mov32RM v148:def [v147+-*1+8 x0 f0 m0 c-]
  Mov64RM v149:def [v147+-*1+0 x0 f0 m0 c-]
  Mov32RI v150:def #0
  Cmp32RI v148:use #0
  Setcc8R #3 v151:def
  Movzx32R8 v152:def v151:use
  Cmovcc64RM #2 v150:usedef k0.0
  Mov32RM v153:def [v149+v150*4+0 x0 f0 m0 c-]
  Cmp32RR v153:use v135:use
  Setcc8R #4 v154:def
  Movzx32R8 v155:def v154:use
  And32RR v152:usedef v155:use
  And32RR v152:usedef v144:use
  Test8RR v0:use v0:use
  Setcc8R #4 v156:def
  Movzx32R8 v157:def v156:use
  Or32RR v152:usedef v157:use
  Test32RR v152:use v152:use
  trap-if #4 #22
  Movzx32R8 v158:def v0:use
  Mov32RI v159:def #126
  Shr32RCl v159:usedef v158:use
  And32RI8 v159:usedef #1
  return v159:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "casts of a branch",
      R"text(B0:
  entry #1 #2 #6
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
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Movzx32R8 v12:def v7:use
  Mov32RI v13:def #16
  Shr32RCl v13:usedef v12:use
  And32RI8 v13:usedef #1
  branch v13:use L2 L3
B2:
  Mov64RM v15:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+0 x0 f0 m0 c-]
  Mov32RM v17:def [v15+-*1+8 x0 f0 m0 c-]
  Mov64RM v18:def [v15+-*1+16 x0 f0 m0 c-]
  Mov64RM v19:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v20:def [v19+-*1+4 x0 f0 m0 c-]
  Movzx32R8 v21:def v7:use
  Lea64RM v22:def [v15+-*1+48 x0 f0 m0 c-]
  Lea32RM v24:def [v21+-*1+-4 x0 f0 m0 c-]
  Mov64RR v25:def v7:use
  Shr64RI8 v25:usedef #32
  Mov32RR v26:def v25:use
  Sub32RR v26:usedef v17:use
  Lea64RM v27:def [v26+-*1+8 x0 f0 m0 c-]
  Lea64RM v23:def [v16+v25*1+0 x0 f0 m0 c-]
  Cmp32RI8 v24:use #1
  Cmovcc64RR #7 v23:usedef v22:use
  Cmovcc64RM #7 v27:usedef k0.0
  Cmp64RR v27:use v18:use
  trap-if #7 #28
  Cmp32RI8 v24:use #1
  Setcc8R #6 v28:def
  Movzx32R8 v29:def v28:use
  Mov32RM v30:def [v23+-*1+0 x0 f0 m0 c-]
  Mov64RM v31:def [v15+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v30:usedef #4
  Lea64RM v32:def [v31+v30*1+0 x0 f0 m0 c-]
  Mov32RM v33:def [v32+-*1+8 x0 f0 m0 c-]
  Mov64RM v34:def [v32+-*1+0 x0 f0 m0 c-]
  Mov32RI v35:def #0
  Cmp32RI v33:use #0
  Setcc8R #3 v36:def
  Movzx32R8 v37:def v36:use
  Cmovcc64RM #2 v35:usedef k0.0
  Mov32RM v38:def [v34+v35*4+0 x0 f0 m0 c-]
  Cmp32RR v38:use v20:use
  Setcc8R #4 v39:def
  Movzx32R8 v40:def v39:use
  And32RR v37:usedef v40:use
  And32RR v37:usedef v29:use
  branch v37:use L4 L5
B3:
  Mov32RI v14:def #4294967295
  return v14:use #0 #0 #0 #0
B4:
  Test8RR v7:use v7:use
  trap-if #4 #24
  Mov64RM v81:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v82:def [v81+-*1+0 x0 f0 m0 c-]
  Mov32RM v83:def [v81+-*1+8 x0 f0 m0 c-]
  Mov64RM v84:def [v81+-*1+16 x0 f0 m0 c-]
  Mov64RR v85:def v7:use
  Shr64RI8 v85:usedef #32
  Mov32RR v86:def v85:use
  Sub32RR v86:usedef v83:use
  Lea64RM v87:def [v86+-*1+10 x0 f0 m0 c-]
  Cmp64RR v87:use v84:use
  trap-if #7 #28
  Movsx32M16 v88:def [v82+v85*1+8 x0 f0 m0 c-]
  return v88:use #0 #0 #0 #0
B5:
  Mov64RM v41:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v42:def [v41+-*1+0 x0 f0 m0 c-]
  Mov32RM v43:def [v41+-*1+8 x0 f0 m0 c-]
  Mov64RM v44:def [v41+-*1+16 x0 f0 m0 c-]
  Mov64RM v45:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v46:def [v45+-*1+8 x0 f0 m0 c-]
  Movzx32R8 v47:def v7:use
  Lea64RM v48:def [v41+-*1+48 x0 f0 m0 c-]
  Lea32RM v50:def [v47+-*1+-4 x0 f0 m0 c-]
  Mov64RR v51:def v7:use
  Shr64RI8 v51:usedef #32
  Mov32RR v52:def v51:use
  Sub32RR v52:usedef v43:use
  Lea64RM v53:def [v52+-*1+8 x0 f0 m0 c-]
  Lea64RM v49:def [v42+v51*1+0 x0 f0 m0 c-]
  Cmp32RI8 v50:use #1
  Cmovcc64RR #7 v49:usedef v48:use
  Cmovcc64RM #7 v53:usedef k0.0
  Cmp64RR v53:use v44:use
  trap-if #7 #28
  Cmp32RI8 v50:use #1
  Setcc8R #6 v54:def
  Movzx32R8 v55:def v54:use
  Mov32RM v56:def [v49+-*1+0 x0 f0 m0 c-]
  Mov64RM v57:def [v41+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v56:usedef #4
  Lea64RM v58:def [v57+v56*1+0 x0 f0 m0 c-]
  Mov32RM v59:def [v58+-*1+8 x0 f0 m0 c-]
  Mov64RM v60:def [v58+-*1+0 x0 f0 m0 c-]
  Mov32RI v61:def #0
  Cmp32RI v59:use #0
  Setcc8R #3 v62:def
  Movzx32R8 v63:def v62:use
  Cmovcc64RM #2 v61:usedef k0.0
  Mov32RM v64:def [v60+v61*4+0 x0 f0 m0 c-]
  Cmp32RR v64:use v46:use
  Setcc8R #4 v65:def
  Movzx32R8 v66:def v65:use
  And32RR v63:usedef v66:use
  And32RR v63:usedef v55:use
  branch v63:use L6 L7
B6:
  Mov32RI v68:def #0
  Test8RR v7:use v7:use
  trap-if #4 #25
  Mov64RM v69:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v70:def [v69+-*1+0 x0 f0 m0 c-]
  Mov32RM v71:def [v69+-*1+8 x0 f0 m0 c-]
  Mov64RM v72:def [v69+-*1+16 x0 f0 m0 c-]
  Mov64RR v73:def v7:use
  Shr64RI8 v73:usedef #32
  Mov32RR v74:def v73:use
  Sub32RR v74:usedef v71:use
  Lea64RM v75:def [v74+-*1+16 x0 f0 m0 c-]
  Cmp64RR v75:use v72:use
  trap-if #7 #28
  Mov32RM v76:def [v70+v73*1+8 x0 f0 m0 c-]
  Mov64RR v77:def v68:use
  Cmp32RR v77:use v76:use
  trap-if #3 #23
  Cmovcc64RM #3 v77:usedef k0.0
  Lea64RM v78:def [v74+v77*1+17 x0 f0 m0 c-]
  Cmp64RR v78:use v72:use
  trap-if #7 #28
  Lea64RM v79:def [v70+v77*1+0 x0 f0 m0 c-]
  Movzx32M8 v80:def [v79+v73*1+16 x0 f0 m0 c-]
  return v80:use #0 #0 #0 #0
B7:
  Mov32RI v67:def #4294967294
  return v67:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffff 0xfffffffe 0x0
)text" },
    { "casts br_on_cast init",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def v0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v3:def #0
  Mov32RI v4:def #3072
  Mov64RM v5:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RR v7:def v3:use
  Shl64RI8 v7:usedef #4
  Lea64RM v8:def [v6+v7*1+0 x0 f0 m0 c-]
  Cmp64RM v3:use [v5+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v8:usedef k0.0
  Mov64RM v9:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v8+-*1+0 x0 f0 m0 c-] v4:use
  Mov64RR v10:def v4:use
  Shr64RI8 v10:usedef #32
  Lea64RM v11:def [-+v10*4+0 x0 f0 m0 c-]
  Lea64RM v12:def [v9+v11*8+0 x0 f0 m0 c-]
  Cmp32RM v10:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v12:usedef k0.0
  Movzx32R8 v13:def v4:use
  Cmp32RI8 v13:use #1
  Cmovcc64RM #5 v12:usedef k0.0
  Mov64MR [v8+-*1+8 x0 f0 m0 c-] v12:use
  Mov32RI v14:def #1
  Mov32RI v15:def #7
  Mov64RR v16:def v15:use
  And32RI v16:usedef #2147483647
  Shl64RI8 v16:usedef #32
  Or64RI v16:usedef #1798
  Mov64RM v17:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v18:def [v17+-*1+0 x0 f0 m0 c-]
  Mov64RR v19:def v14:use
  Shl64RI8 v19:usedef #4
  Lea64RM v20:def [v18+v19*1+0 x0 f0 m0 c-]
  Cmp64RM v14:use [v17+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v20:usedef k0.0
  Mov64RM v21:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v20+-*1+0 x0 f0 m0 c-] v16:use
  Mov64RR v22:def v16:use
  Shr64RI8 v22:usedef #32
  Lea64RM v23:def [-+v22*4+0 x0 f0 m0 c-]
  Lea64RM v24:def [v21+v23*8+0 x0 f0 m0 c-]
  Cmp32RM v22:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v24:usedef k0.0
  Movzx32R8 v25:def v16:use
  Cmp32RI8 v25:use #1
  Cmovcc64RM #5 v24:usedef k0.0
  Mov64MR [v20+-*1+8 x0 f0 m0 c-] v24:use
  Mov32RI v26:def #2
  Mov32RI v27:def #6
  Mov64RM v28:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v29:def [v28+-*1+24 x0 f0 m0 c-]
  Lea64RM v30:def [v29+-*1+16 x0 f0 m0 c-]
  Cmp64RM v30:use [v28+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v31:def
  Movzx32R8 v32:def v31:use
  Mov64RM v33:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RI v33:use #1
  Setcc8R #3 v34:def
  Movzx32R8 v35:def v34:use
  Mov64RM v36:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v37:def [v36+-*1+7 x0 f0 m0 c-]
  Test32RR v37:use v37:use
  Setcc8R #4 v38:def
  Movzx32R8 v39:def v38:use
  And32RR v32:usedef v35:use
  And32RR v32:usedef v39:use
  Mov64RR v40:def v29:use
  Shl64RI8 v40:usedef #32
  Or64RI v40:usedef #1796
  Mov64RR v41:def v33:use
  Sub64RI v41:usedef #1
  Test32RR v32:use v32:use
  Cmovcc64RM #4 v40:usedef k0.0
  Cmovcc64RR #4 v30:usedef v29:use
  Cmovcc64RR #4 v41:usedef v33:use
  Mov64MR [v28+-*1+24 x0 f0 m0 c-] v30:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v41:use
  compare-branch #70 #4 v40:use v40:use L2 L3
B2:
  Mov64RM v51:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v51+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v51+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v51+-*1+0 x0 f0 m0 c-] v27:use
  Mov32RI v52:def #539
  Mov32RI v53:def #1
  Mov32RI v54:def #0
  Mov64RR v55:def p0.15:use
  Mov64RR v56:def p0.14:use
  call-stub #26 v55:use v56:use v52:use v53:use v54:use #0 ? v57:def v58:def
  Test64RR v57:use v57:use
  trap-if-pending #5
  Jmp L4
B3:
  Mov64RM v42:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v43:def [v42+-*1+0 x0 f0 m0 c-]
  Mov32RM v44:def [v42+-*1+8 x0 f0 m0 c-]
  Mov64RM v45:def [v42+-*1+16 x0 f0 m0 c-]
  Mov64RR v46:def v40:use
  Shr64RI8 v46:usedef #32
  Mov32RR v47:def v46:use
  Sub32RR v47:usedef v44:use
  Lea64RM v48:def [v47+-*1+10 x0 f0 m0 c-]
  Cmp64RR v48:use v45:use
  trap-if #7 #28
  Mov16MR [v43+v46*1+8 x0 f0 m0 c-] v27:use
  Mov64RM v49:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v50:def [v49+-*1+4 x0 f0 m0 c-]
  Mov32MR [v43+v46*1+0 x0 f0 m0 c-] v50:use
  Jmp L4
B4:
  Mov64RM v60:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v61:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v62:def [v61+-*1+0 x0 f0 m0 c-]
  Mov64RR v63:def v26:use
  Shl64RI8 v63:usedef #4
  Lea64RM v64:def [v62+v63*1+0 x0 f0 m0 c-]
  Cmp64RM v26:use [v61+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v64:usedef k0.0
  Mov64RM v65:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v64+-*1+0 x0 f0 m0 c-] v59:use
  Mov64RR v66:def v59:use
  Shr64RI8 v66:usedef #32
  Lea64RM v67:def [-+v66*4+0 x0 f0 m0 c-]
  Lea64RM v68:def [v65+v67*8+0 x0 f0 m0 c-]
  Cmp32RM v66:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v68:usedef k0.0
  Movzx32R8 v69:def v59:use
  Cmp32RI8 v69:use #1
  Cmovcc64RM #5 v68:usedef k0.0
  Mov64MR [v64+-*1+8 x0 f0 m0 c-] v68:use
  Mov32RI v70:def #3
  Mov32RI v71:def #5
  Mov32RI v72:def #3
  Mov64RR v73:def v72:use
  Lea64RM v74:def [v73+-*1+23 x0 f0 m0 c-]
  Mov64RR v75:def v74:use
  And64RI8 v75:usedef #-8
  Mov32RI v76:def #65544
  Mov64RR v77:def v75:use
  Mov64RR v78:def v76:use
  Cmp32RI8 v72:use #64
  Cmovcc64RR #7 v77:usedef v78:use
  Mov64RM v79:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v80:def [v79+-*1+24 x0 f0 m0 c-]
  Mov64RR v81:def v80:use
  Add64RR v81:usedef v77:use
  Mov64RR v82:def v77:use
  Add64RI v82:usedef #63
  Shr64RI8 v82:usedef #6
  Cmp64RM v81:use [v79+-*1+32 x0 f0 m0 c-]
  Setcc8R #6 v83:def
  Movzx32R8 v84:def v83:use
  Mov64RM v85:def [p0.15+-*1+8 x0 f0 m0 c-]
  Cmp64RR v85:use v82:use
  Setcc8R #3 v86:def
  Movzx32R8 v87:def v86:use
  Mov64RM v88:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v89:def [v88+-*1+7 x0 f0 m0 c-]
  Test32RR v89:use v89:use
  Setcc8R #4 v90:def
  Movzx32R8 v91:def v90:use
  And32RR v84:usedef v87:use
  And32RR v84:usedef v91:use
  Mov64RR v92:def v80:use
  Shl64RI8 v92:usedef #32
  Or64RI v92:usedef #1797
  Mov64RR v93:def v85:use
  Sub64RR v93:usedef v82:use
  Test32RR v84:use v84:use
  Cmovcc64RM #4 v92:usedef k0.0
  Cmovcc64RR #4 v81:usedef v80:use
  Cmovcc64RR #4 v93:usedef v85:use
  Mov64MR [v79+-*1+24 x0 f0 m0 c-] v81:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v93:use
  compare-branch #70 #4 v92:use v92:use L5 L6
B5:
  Mov64RM v118:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v118+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v118+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v118+-*1+0 x0 f0 m0 c-] v71:use
  Mov64MI32 [v118+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v118+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v118+-*1+16 x0 f0 m0 c-] v72:use
  Mov32RI v119:def #545
  Mov32RI v120:def #2
  Mov32RI v121:def #0
  Mov64RR v122:def p0.15:use
  Mov64RR v123:def p0.14:use
  call-stub #26 v122:use v123:use v119:use v120:use v121:use #0 ? v124:def v125:def
  Test64RR v124:use v124:use
  trap-if-pending #5
  Jmp L10
B6:
  Mov64RM v94:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v95:def [v94+-*1+0 x0 f0 m0 c-]
  Mov32RM v96:def [v94+-*1+8 x0 f0 m0 c-]
  Mov64RM v97:def [v94+-*1+16 x0 f0 m0 c-]
  Mov64RM v98:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v99:def [v98+-*1+8 x0 f0 m0 c-]
  Mov64RR v100:def v92:use
  Shr64RI8 v100:usedef #32
  Mov32RR v101:def v100:use
  Sub32RR v101:usedef v96:use
  Lea64RM v102:def [v101+-*1+4 x0 f0 m0 c-]
  Cmp64RR v102:use v97:use
  trap-if #7 #28
  Mov32MR [v95+v100*1+0 x0 f0 m0 c-] v99:use
  Lea64RM v103:def [v101+-*1+12 x0 f0 m0 c-]
  Cmp64RR v103:use v97:use
  trap-if #7 #28
  Mov32MR [v95+v100*1+8 x0 f0 m0 c-] v72:use
  Mov32RI v104:def #0
  Jmp L7
B7:
  compare-branch #63 #2 v105:use #3 L8 L9
B8:
  Mov64RM v106:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v107:def [v106+-*1+0 x0 f0 m0 c-]
  Mov32RM v108:def [v106+-*1+8 x0 f0 m0 c-]
  Mov64RM v109:def [v106+-*1+16 x0 f0 m0 c-]
  Mov64RR v110:def v92:use
  Shr64RI8 v110:usedef #32
  Mov32RR v111:def v110:use
  Sub32RR v111:usedef v108:use
  Lea64RM v112:def [v111+-*1+16 x0 f0 m0 c-]
  Cmp64RR v112:use v109:use
  trap-if #7 #28
  Mov32RM v113:def [v107+v110*1+8 x0 f0 m0 c-]
  Mov32RR v114:def v105:use
  Cmp32RR v114:use v113:use
  trap-if #3 #23
  Cmovcc64RM #3 v114:usedef k0.0
  Lea64RM v115:def [v111+v114*1+17 x0 f0 m0 c-]
  Cmp64RR v115:use v109:use
  trap-if #7 #28
  Lea64RM v116:def [v107+v114*1+0 x0 f0 m0 c-]
  Mov8MR [v116+v110*1+16 x0 f0 m0 c-] v71:use
  Lea32RM v117:def [v105+-*1+1 x0 f0 m0 c-]
  Jmp L7
B9:
  Jmp L10
B10:
  Mov64RM v127:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v128:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v129:def [v128+-*1+0 x0 f0 m0 c-]
  Mov64RR v130:def v70:use
  Shl64RI8 v130:usedef #4
  Lea64RM v131:def [v129+v130*1+0 x0 f0 m0 c-]
  Cmp64RM v70:use [v128+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v131:usedef k0.0
  Mov64RM v132:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v131+-*1+0 x0 f0 m0 c-] v126:use
  Mov64RR v133:def v126:use
  Shr64RI8 v133:usedef #32
  Lea64RM v134:def [-+v133*4+0 x0 f0 m0 c-]
  Lea64RM v135:def [v132+v134*8+0 x0 f0 m0 c-]
  Cmp32RM v133:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v135:usedef k0.0
  Movzx32R8 v136:def v126:use
  Cmp32RI8 v136:use #1
  Cmovcc64RM #5 v135:usedef k0.0
  Mov64MR [v131+-*1+8 x0 f0 m0 c-] v135:use
  Mov32RI v137:def #4
  Mov64RR v138:def v1:use
  And64RI v138:usedef #-65281
  Mov32RI v139:def #1792
  Mov32RI v140:def #3072
  Test8RR v1:use v1:use
  Cmovcc32RR #4 v139:usedef v140:use
  Or64RR v138:usedef v139:use
  Mov64RM v141:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov64RM v142:def [v141+-*1+0 x0 f0 m0 c-]
  Mov64RR v143:def v137:use
  Shl64RI8 v143:usedef #4
  Lea64RM v144:def [v142+v143*1+0 x0 f0 m0 c-]
  Cmp64RM v137:use [v141+-*1+8 x0 f0 m0 c-]
  trap-if #3 #5
  Cmovcc64RM #3 v144:usedef k0.0
  Mov64RM v145:def [p0.15+-*1+56 x0 f0 m0 c-]
  Mov64MR [v144+-*1+0 x0 f0 m0 c-] v138:use
  Mov64RR v146:def v138:use
  Shr64RI8 v146:usedef #32
  Lea64RM v147:def [-+v146*4+0 x0 f0 m0 c-]
  Lea64RM v148:def [v145+v147*8+0 x0 f0 m0 c-]
  Cmp32RM v146:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v148:usedef k0.0
  Movzx32R8 v149:def v138:use
  Cmp32RI8 v149:use #1
  Cmovcc64RM #5 v148:usedef k0.0
  Mov64MR [v144+-*1+8 x0 f0 m0 c-] v148:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0x0 0xc00 0x1 0x7 0x2 0x6 0x21b 0x1 0x0 0x3 0x5 0x3 0x10008 0x0 0x221 0x2 0x0 0x4
)text" },
    { "casts br_on_cast i31",
      R"text(B0:
  entry #1 #2 #5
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
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Movzx32R8 v12:def v7:use
  Mov32RI v13:def #64
  Shr32RCl v13:usedef v12:use
  And32RI8 v13:usedef #1
  branch v13:use L2 L3
B2:
  Test8RR v7:use v7:use
  trap-if #4 #26
  Mov64RR v15:def v7:use
  Shr64RI8 v15:usedef #32
  return v15:use #0 #0 #0 #0
B3:
  Mov32RI v14:def #4294967295
  return v14:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffff
)text" },
    { "casts br_on_cast array",
      R"text(B0:
  entry #1 #2 #5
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
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Movzx32R8 v12:def v7:use
  Mov32RI v13:def #32
  Shr32RCl v13:usedef v12:use
  And32RI8 v13:usedef #1
  branch v13:use L2 L3
B2:
  Test8RR v7:use v7:use
  trap-if #4 #25
  Mov64RM v15:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v16:def [v15+-*1+0 x0 f0 m0 c-]
  Mov32RM v17:def [v15+-*1+8 x0 f0 m0 c-]
  Mov64RM v18:def [v15+-*1+16 x0 f0 m0 c-]
  Mov64RR v19:def v7:use
  Shr64RI8 v19:usedef #32
  Mov32RR v20:def v19:use
  Sub32RR v20:usedef v17:use
  Lea64RM v21:def [v20+-*1+16 x0 f0 m0 c-]
  Cmp64RR v21:use v18:use
  trap-if #7 #28
  Mov32RM v22:def [v16+v19*1+8 x0 f0 m0 c-]
  return v22:use #0 #0 #0 #0
B3:
  Mov32RI v14:def #4294967295
  return v14:use #0 #0 #0 #0
constants: 0x0
register constants: 0xffffffff
)text" },
    { "casts br_on_cast null",
      R"text(B0:
  entry #1 #2 #6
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
  Mov64RM v8:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  Mov32RM v10:def [v8+-*1+8 x0 f0 m0 c-]
  Mov64RM v11:def [v8+-*1+16 x0 f0 m0 c-]
  Movzx32R8 v12:def v7:use
  Mov32RI v13:def #17
  Shr32RCl v13:usedef v12:use
  And32RI8 v13:usedef #1
  branch v13:use L2 L3
B2:
  Mov32RI v15:def #1
  return v15:use #0 #0 #0 #0
B3:
  Jmp L4
B4:
  Mov32RI v14:def #0
  return v14:use #0 #0 #0 #0
constants: 0x0
register constants: 0x0 0x1
)text" },
