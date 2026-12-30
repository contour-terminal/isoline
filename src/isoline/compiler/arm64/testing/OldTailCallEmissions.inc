// SPDX-License-Identifier: Apache-2.0
// What arm64's C++ emitters of the tail calls (FunctionSelection::emitRow()'s TailCall and TailCallIndirect,
// emitTailThroughRow(), emitTailCall()) selected for tailCallCases(), captured before their rows were converted to steps
// (#541's L5) by Arm64Steps.captureOldTailCallFamilyEmissions at 3f94437ae, since removed: each case's name, then labelledTextOf() its function.
// TrapIfZeroSubject names its index's width since #576.
// clang-format off
    { "tail direct i32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
TailCallDirect #1 #4 #2 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct i32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
TailCallDirect #1 #4 #3 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct i32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDirect #1 #12 #11 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #16
)text" },
    { "tail direct i32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDirect #1 #23 #22 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #96
)text" },
    { "tail direct i64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
TailCallDirect #1 #4 #2 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct i64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
TailCallDirect #1 #4 #3 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct i64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDirect #1 #12 #11 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #16
)text" },
    { "tail direct i64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDirect #1 #23 #22 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #96
)text" },
    { "tail direct f32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
TailCallDirect #1 #4 #2 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct f32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
TailCallDirect #1 #4 #3 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct f32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDirect #1 #12 #11 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #16
)text" },
    { "tail direct f32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDirect #1 #23 #22 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #96
)text" },
    { "tail direct f64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
TailCallDirect #1 #4 #2 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct f64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
TailCallDirect #1 #4 #3 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct f64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDirect #1 #12 #11 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #16
)text" },
    { "tail direct f64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDirect #1 #23 #22 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #96
)text" },
    { "tail direct v128 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
TailCallDirect #1 #4 #2 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct v128 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
TailCallDirect #1 #4 #3 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct v128 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDirect #1 #12 #11 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #16
)text" },
    { "tail direct v128 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,16]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,32]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,48]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,64]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,80]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,96]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,112]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,128]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,144]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,160]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,176]
TailCallDirect #1 #23 #22 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #192
)text" },
    { "tail direct funcref x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
TailCallDirect #1 #4 #2 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct funcref x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
TailCallDirect #1 #4 #3 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct funcref x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDirect #1 #12 #11 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #16
)text" },
    { "tail direct funcref x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDirect #1 #23 #22 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #96
)text" },
    { "tail direct i32 x10 ->  at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
TailCallDirect #1 #13 #11 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #16
)text" },
    { "tail direct i32 x10 -> i32 i32 i32 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDirect #1 #13 #14 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #16
)text" },
    { "tail direct i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDirect #1 #13 #19 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #16
)text" },
    { "tail direct i32 x2 -> i32 at 1",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
CallDirect #2 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
TailCallDirect #1 #5 #4 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail direct i32 x2 -> i32 at 2",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
B L2
SubImmediateW vg5:d vg3:u #1 #0
CbnzW vg5:u L3
B L4
LdrX vg6:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg7:d pg32:u vg4:u
Poll vg7:ud vg6:u #1 ?6
B L2
StrX vg4:u [pg28,-,s1,x0,f0,c-,8]
TailCallDirect #1 #6 #4 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6
)text" },
    { "tail import i32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail import i32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #0 #1
)text" },
    { "tail import i32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg6:u #12 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
)text" },
    { "tail import i32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg6:u #23 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
)text" },
    { "tail import i64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail import i64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #1 #1
)text" },
    { "tail import i64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg6:u #12 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
)text" },
    { "tail import i64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg6:u #23 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
)text" },
    { "tail import f32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail import f32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #2 #1
)text" },
    { "tail import f32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg6:u #12 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
)text" },
    { "tail import f32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg6:u #23 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
)text" },
    { "tail import f64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail import f64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #3 #1
)text" },
    { "tail import f64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg6:u #12 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
)text" },
    { "tail import f64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg6:u #23 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
)text" },
    { "tail import v128 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail import v128 x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #6 #1
)text" },
    { "tail import v128 x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg6:u #12 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
)text" },
    { "tail import v128 x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,16]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,32]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,48]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,64]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,80]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,96]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,112]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,128]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,144]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,160]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,176]
TailCallDispatched vg6:u #23 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
)text" },
    { "tail import funcref x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail import funcref x1 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
TailCallDispatched vg6:u #4 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #4 #1
)text" },
    { "tail import funcref x9 -> i64 at 0",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg6:u #12 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
)text" },
    { "tail import funcref x20 -> i64 at 0",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg6:u #23 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
)text" },
    { "tail import i32 x10 ->  at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg6:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
)text" },
    { "tail import i32 x10 -> i32 i32 i32 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
LdrX vg4:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg7:d vg6:u vg5:u #0 #5
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg7:u #13 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
)text" },
    { "tail import i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
LdrX vg4:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg7:d vg6:u vg5:u #0 #5
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg7:u #13 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #2 #6 #3 #6 #1 #4 #0 #1
)text" },
    { "tail import i32 x2 -> i32 at 1",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdrX vg5:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg6:d [vg5,-,s1,x0,f0,c-,0]
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg8:d vg7:u vg6:u #0 #5
TailCallDispatched vg8:u #5 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #2 #0 #0 #0
)text" },
    { "tail import i32 x2 -> i32 at 2",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
B L2
SubImmediateW vg5:d vg3:u #1 #0
CbnzW vg5:u L3
B L4
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg11:d pg32:u vg4:u
Poll vg11:ud vg10:u #1 ?6
B L2
StrX vg4:u [pg28,-,s1,x0,f0,c-,8]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg9:d vg8:u vg7:u #0 #5
TailCallDispatched vg9:u #6 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #2 #0 #0 #0
)text" },
    { "tail indirect i32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail indirect i32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #5 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #0 #1
)text" },
    { "tail indirect i32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg10:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
)text" },
    { "tail indirect i32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg10:u #24 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
)text" },
    { "tail indirect i64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail indirect i64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #5 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #1 #1
)text" },
    { "tail indirect i64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg10:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
)text" },
    { "tail indirect i64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg10:u #24 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
)text" },
    { "tail indirect f32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail indirect f32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #5 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #2 #1
)text" },
    { "tail indirect f32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg10:u #13 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
)text" },
    { "tail indirect f32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg10:u #24 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
)text" },
    { "tail indirect f64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail indirect f64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #5 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #3 #1
)text" },
    { "tail indirect f64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg10:u #13 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
)text" },
    { "tail indirect f64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg10:u #24 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
)text" },
    { "tail indirect v128 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail indirect v128 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #5 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #6 #1
)text" },
    { "tail indirect v128 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg10:u #13 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
)text" },
    { "tail indirect v128 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,16]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,32]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,48]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,64]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,80]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,96]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,112]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,128]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,144]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,160]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,176]
TailCallDispatched vg10:u #24 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
)text" },
    { "tail indirect funcref x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail indirect funcref x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
TailCallDispatched vg10:u #5 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #4 #1
)text" },
    { "tail indirect funcref x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg10:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
)text" },
    { "tail indirect funcref x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg10:u #24 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
)text" },
    { "tail indirect i32 x10 ->  at 0",
      R"text(Entry #1 #1 #14
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
MoveConstant vg3:d #0 #0
LdrX vg4:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg3:u
SubsX pg32:d vg7:u vg6:u
TrapIfSubject #2 #6 vg7:u
AddShiftedX vg8:d vg5:u vg7:u #0 #4
CselX vg9:d vg8:u pg32:u #3
LdurX vg10:d [vg9,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg10:u #7 vg3:u #0
LdrW vg11:d [vg10,-,s1,x0,f0,c-,16]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg13:d [vg12,-,s1,x0,f0,c-,0]
SubsW pg32:d vg11:u vg13:u
TrapIf #1 #8
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg10:u #14 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
)text" },
    { "tail indirect i32 x10 -> i32 i32 i32 at 0",
      R"text(Entry #1 #1 #14
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
MoveConstant vg4:d #0 #0
LdrX vg5:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg6:d vg7:d [vg5,-,s1,x0,f0,c-,0]
OrrW vg8:d pg32:u vg4:u
SubsX pg32:d vg8:u vg7:u
TrapIfSubject #2 #6 vg8:u
AddShiftedX vg9:d vg6:u vg8:u #0 #4
CselX vg10:d vg9:u pg32:u #3
LdurX vg11:d [vg10,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg11:u #7 vg4:u #0
LdrW vg12:d [vg11,-,s1,x0,f0,c-,16]
LdrX vg13:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg14:d [vg13,-,s1,x0,f0,c-,0]
SubsW pg32:d vg12:u vg14:u
TrapIf #1 #8
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg11:u #14 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
)text" },
    { "tail indirect i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64 at 0",
      R"text(Entry #1 #1 #14
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
MoveConstant vg4:d #0 #0
LdrX vg5:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg6:d vg7:d [vg5,-,s1,x0,f0,c-,0]
OrrW vg8:d pg32:u vg4:u
SubsX pg32:d vg8:u vg7:u
TrapIfSubject #2 #6 vg8:u
AddShiftedX vg9:d vg6:u vg8:u #0 #4
CselX vg10:d vg9:u pg32:u #3
LdurX vg11:d [vg10,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg11:u #7 vg4:u #0
LdrW vg12:d [vg11,-,s1,x0,f0,c-,16]
LdrX vg13:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg14:d [vg13,-,s1,x0,f0,c-,0]
SubsW pg32:d vg12:u vg14:u
TrapIf #1 #8
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg11:u #14 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #2 #6 #3 #6 #1 #4 #0 #1
)text" },
    { "tail indirect i32 x2 -> i32 at 1",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
CallDirect #2 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
MoveConstant vg5:d #0 #0
LdrX vg6:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg7:d vg8:d [vg6,-,s1,x0,f0,c-,0]
OrrW vg9:d pg32:u vg5:u
SubsX pg32:d vg9:u vg8:u
TrapIfSubject #2 #6 vg9:u
AddShiftedX vg10:d vg7:u vg9:u #0 #4
CselX vg11:d vg10:u pg32:u #3
LdurX vg12:d [vg11,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg12:u #7 vg5:u #0
LdrW vg13:d [vg12,-,s1,x0,f0,c-,16]
LdrX vg14:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg15:d [vg14,-,s1,x0,f0,c-,0]
SubsW pg32:d vg13:u vg15:u
TrapIf #1 #8
TailCallDispatched vg12:u #6 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #2 #0 #0 #0
)text" },
    { "tail indirect i32 x2 -> i32 at 2",
      R"text(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
B L2
SubImmediateW vg5:d vg3:u #1 #0
CbnzW vg5:u L3
B L4
LdrX vg17:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg18:d pg32:u vg4:u
Poll vg18:ud vg17:u #1 ?6
B L2
MoveConstant vg6:d #0 #0
StrX vg4:u [pg28,-,s1,x0,f0,c-,8]
LdrX vg7:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg8:d vg9:d [vg7,-,s1,x0,f0,c-,0]
OrrW vg10:d pg32:u vg6:u
SubsX pg32:d vg10:u vg9:u
TrapIfSubject #2 #6 vg10:u
AddShiftedX vg11:d vg8:u vg10:u #0 #4
CselX vg12:d vg11:u pg32:u #3
LdurX vg13:d [vg12,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg13:u #7 vg6:u #0
LdrW vg14:d [vg13,-,s1,x0,f0,c-,16]
LdrX vg15:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg16:d [vg15,-,s1,x0,f0,c-,0]
SubsW pg32:d vg14:u vg16:u
TrapIf #1 #8
TailCallDispatched vg13:u #7 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #2 #0 #0 #0
)text" },
    { "tail reference i32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail reference i32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #5 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #0 #1
)text" },
    { "tail reference i32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg11:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
)text" },
    { "tail reference i32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg11:u #24 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
)text" },
    { "tail reference i64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail reference i64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #5 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #1 #1
)text" },
    { "tail reference i64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg11:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
)text" },
    { "tail reference i64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg11:u #24 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
)text" },
    { "tail reference f32 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail reference f32 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #5 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #2 #1
)text" },
    { "tail reference f32 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg11:u #13 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
)text" },
    { "tail reference f32 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg11:u #24 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
)text" },
    { "tail reference f64 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail reference f64 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #5 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #3 #1
)text" },
    { "tail reference f64 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg11:u #13 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
)text" },
    { "tail reference f64 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
StrD vf1:u [pg31,-,s1,x0,f0,c-,8]
StrD vf1:u [pg31,-,s1,x0,f0,c-,16]
StrD vf1:u [pg31,-,s1,x0,f0,c-,24]
StrD vf1:u [pg31,-,s1,x0,f0,c-,32]
StrD vf1:u [pg31,-,s1,x0,f0,c-,40]
StrD vf1:u [pg31,-,s1,x0,f0,c-,48]
StrD vf1:u [pg31,-,s1,x0,f0,c-,56]
StrD vf1:u [pg31,-,s1,x0,f0,c-,64]
StrD vf1:u [pg31,-,s1,x0,f0,c-,72]
StrD vf1:u [pg31,-,s1,x0,f0,c-,80]
StrD vf1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg11:u #24 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
)text" },
    { "tail reference v128 x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail reference v128 x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #5 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #6 #1
)text" },
    { "tail reference v128 x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg11:u #13 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #9 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
)text" },
    { "tail reference v128 x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,16]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,32]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,48]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,64]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,80]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,96]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,112]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,128]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,144]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,160]
StrQ vf1:u [pg31,-,s1,x0,f0,c-,176]
TailCallDispatched vg11:u #24 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 #20 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
)text" },
    { "tail reference funcref x0 -> i64 at 0",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #4 vg0:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #1
)text" },
    { "tail reference funcref x1 -> i64 at 0",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
TailCallDispatched vg11:u #5 vg0:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #1 #4 #1
)text" },
    { "tail reference funcref x9 -> i64 at 0",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
TailCallDispatched vg11:u #13 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #9 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
)text" },
    { "tail reference funcref x20 -> i64 at 0",
      R"text(Entry #1 #1 #24
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
StrX vg1:u [pg31,-,s1,x0,f0,c-,16]
StrX vg1:u [pg31,-,s1,x0,f0,c-,24]
StrX vg1:u [pg31,-,s1,x0,f0,c-,32]
StrX vg1:u [pg31,-,s1,x0,f0,c-,40]
StrX vg1:u [pg31,-,s1,x0,f0,c-,48]
StrX vg1:u [pg31,-,s1,x0,f0,c-,56]
StrX vg1:u [pg31,-,s1,x0,f0,c-,64]
StrX vg1:u [pg31,-,s1,x0,f0,c-,72]
StrX vg1:u [pg31,-,s1,x0,f0,c-,80]
StrX vg1:u [pg31,-,s1,x0,f0,c-,88]
TailCallDispatched vg11:u #24 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #20 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
)text" },
    { "tail reference i32 x10 ->  at 0",
      R"text(Entry #1 #1 #14
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,4]
MoveConstant vg5:d #1 #1
OrrShiftedX vg6:d vg5:u vg4:u #0 #32
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg8:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg6:u #255
TrapIf #0 #9
UbfmX vg9:d vg6:u #32 #63
AddShiftedX vg10:d vg7:u vg9:u #0 #5
SubsX pg32:d vg9:u vg8:u
CselX vg11:d vg10:u pg32:u #3
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg11:u #14 vg0:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
)text" },
    { "tail reference i32 x10 -> i32 i32 i32 at 0",
      R"text(Entry #1 #1 #14
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
LdrX vg4:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg5:d [vg4,-,s1,x0,f0,c-,4]
MoveConstant vg6:d #1 #1
OrrShiftedX vg7:d vg6:u vg5:u #0 #32
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg7:u #255
TrapIf #0 #9
UbfmX vg10:d vg7:u #32 #63
AddShiftedX vg11:d vg8:u vg10:u #0 #5
SubsX pg32:d vg10:u vg9:u
CselX vg12:d vg11:u pg32:u #3
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg12:u #14 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
)text" },
    { "tail reference i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64 at 0",
      R"text(Entry #1 #1 #14
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B L1
LdrX vg4:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg5:d [vg4,-,s1,x0,f0,c-,4]
MoveConstant vg6:d #1 #1
OrrShiftedX vg7:d vg6:u vg5:u #0 #32
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg7:u #255
TrapIf #0 #9
UbfmX vg10:d vg7:u #32 #63
AddShiftedX vg11:d vg8:u vg10:u #0 #5
SubsX pg32:d vg10:u vg9:u
CselX vg12:d vg11:u pg32:u #3
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
TailCallDispatched vg12:u #14 vg1:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg0:u ?6 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #2 #6 #3 #6 #1 #4 #0 #1
)text" },
    { "tail reference i32 x2 -> i32 at 1",
      R"text(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
CallDirect #2 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdrX vg5:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg6:d [vg5,-,s1,x0,f0,c-,4]
MoveConstant vg7:d #1 #1
OrrShiftedX vg8:d vg7:u vg6:u #0 #32
LdrX vg9:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg10:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg8:u #255
TrapIf #0 #9
UbfmX vg11:d vg8:u #32 #63
AddShiftedX vg12:d vg9:u vg11:u #0 #5
SubsX pg32:d vg11:u vg10:u
CselX vg13:d vg12:u pg32:u #3
TailCallDispatched vg13:u #6 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #2 #0 #0 #0
)text" },
    { "tail reference i32 x2 -> i32 at 2",
      R"text(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
B L2
SubImmediateW vg5:d vg3:u #1 #0
CbnzW vg5:u L3
B L4
LdrX vg15:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg16:d pg32:u vg4:u
Poll vg16:ud vg15:u #1 ?6
B L2
LdrX vg6:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,4]
MoveConstant vg8:d #1 #1
OrrShiftedX vg9:d vg8:u vg7:u #0 #32
StrX vg4:u [pg28,-,s1,x0,f0,c-,8]
LdrX vg10:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg11:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg9:u #255
TrapIf #0 #9
UbfmX vg12:d vg9:u #32 #63
AddShiftedX vg13:d vg10:u vg12:u #0 #5
SubsX pg32:d vg12:u vg11:u
CselX vg14:d vg13:u pg32:u #3
TailCallDispatched vg14:u #7 vg4:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #2 #0 #0 #0
)text" },
