// SPDX-License-Identifier: Apache-2.0
// What arm64's C++ emitters of the calls and returns (FunctionSelection::emitCall(), callThroughRow(), emitReturn(),
// emitRow()'s CallStub) selected for callCases(), captured before their rows were converted to steps (#541's L4) by
// Arm64Steps.captureOldCallFamilyEmissions at 3b5b03e7c, since removed: each case's name, then labelledTextOf() its function.
// TrapIfZeroSubject names its index's width since #576.
// clang-format off
    { "direct i32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #9 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #11 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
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
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #96
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #22 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i64 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i64 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #9 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i64 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #11 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i64 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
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
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #96
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #22 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f32 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f32 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #9 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f32 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #11 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f32 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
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
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg2:d #0 #0 #0 #96
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #22 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f64 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f64 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #9 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f64 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #11 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct f64 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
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
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg2:d #0 #0 #0 #96
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #22 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct v128 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct v128 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct v128 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #9 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct v128 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #11 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct v128 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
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
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg2:d #0 #0 #0 #192
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #22 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct funcref x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct funcref x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct funcref x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #9 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct funcref x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #11 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct funcref x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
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
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #96
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #22 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x10 -> ",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0 #16
SubsImmediateX vg2:d vg0:u #1 #0
CselX vg3:d vg2:u vg0:u #2
LdpX vg4:d vg5:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg6:d vg5:u #1 #0
AddImmediateX vg7:d vg4:u #12 #0
StpX vg7:u vg6:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "direct i32 x10 -> i32",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #12 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x10 -> f64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf2:d #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #12 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf2:u #0
)text" },
    { "direct i32 x10 -> v128",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf2:d #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #12 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf2:u #0
)text" },
    { "direct i32 x10 -> funcref",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d #0 #0 #0 #16
SubsImmediateX vg3:d vg0:u #1 #0
CselX vg4:d vg3:u vg0:u #2
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #12 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u #0 #0 #0
)text" },
    { "direct i32 x10 -> i32 i64 f32 f64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDirect #1 vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg2:d vg3:d vf4:d vf5:d #16
SubsImmediateX vg6:d vg0:u #1 #0
CselX vg7:d vg6:u vg0:u #2
LdpX vg8:d vg9:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg10:d vg9:u #1 #0
AddImmediateX vg11:d vg8:u #12 #0
StpX vg11:u vg10:u [pg28,-,s1,x0,f0,c-,16]
Return vg2:u vg3:u vf4:u vf5:u
)text" },
    { "direct i32 x10 -> i32 i32 i32",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
B L1
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg3:d pg31:u #16 #0
CallDirect #1 vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg3:u ?6 vg4:d vg5:d #0 #0 #16
LdrX vg6:d [pg31,-,s1,x0,f0,c-,16]
SubsImmediateX vg7:d vg1:u #1 #0
CselX vg8:d vg7:u vg1:u #2
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #12 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
StrX vg6:u [vg0,-,s1,x0,f0,c-,0]
Return vg4:u vg5:u #0 #0
)text" },
    { "direct i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
B L1
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg3:d pg31:u #16 #0
CallDirect #1 vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg3:u ?6 vg6:d vg7:d vf4:d vf5:d #16
LdrD vf8:d [pg31,-,s1,x0,f0,c-,16]
LdrQ vf9:d [pg31,-,s1,x0,f0,c-,32]
LdrX vg10:d [pg31,-,s1,x0,f0,c-,48]
LdrX vg11:d [pg31,-,s1,x0,f0,c-,56]
SubsImmediateX vg12:d vg1:u #1 #0
CselX vg13:d vg12:u vg1:u #2
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
StrD vf8:u [vg0,-,s1,x0,f0,c-,0]
StrQ vf9:u [vg0,-,s1,x0,f0,c-,16]
StrX vg10:u [vg0,-,s1,x0,f0,c-,32]
StrX vg11:u [vg0,-,s1,x0,f0,c-,40]
Return vg6:u vg7:u vf4:u vf5:u
)text" },
    { "import i32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #1 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #7 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #9 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #9 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #11 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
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
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #20 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #22 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i64 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #1 #1 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i64 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #7 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #9 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i64 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #9 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #11 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i64 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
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
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #20 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #22 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f32 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #1 #2 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f32 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg7:d #0 #0 #0 #7 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #9 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f32 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg7:d #0 #0 #0 #9 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #11 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f32 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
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
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg7:d #0 #0 #0 #20 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #22 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f64 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #1 #3 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f64 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg7:d #0 #0 #0 #7 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #9 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f64 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg7:d #0 #0 #0 #9 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #11 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import f64 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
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
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg7:d #0 #0 #0 #20 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #22 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import v128 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import v128 x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #1 #6 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import v128 x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg7:d #0 #0 #0 #7 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #9 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import v128 x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg7:d #0 #0 #0 #9 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #11 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import v128 x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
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
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg7:d #0 #0 #0 #20 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #22 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import funcref x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import funcref x1 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #1 #4 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #3 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import funcref x7 -> i64",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #7 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #9 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import funcref x9 -> i64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #9 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #11 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import funcref x20 -> i64",
      R"text(Entry #1 #1 #22
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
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
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #20 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #22 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x10 -> ",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
RestoreInstanceContext vg6:u
LdrX vg7:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg8:d vg9:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg10:d vg9:u #1 #0
AddImmediateX vg11:d vg8:u #12 #0
StpX vg11:u vg10:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "import i32 x10 -> i32",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #12 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x10 -> f64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf7:d #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #3
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #12 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf7:u #0
)text" },
    { "import i32 x10 -> v128",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf7:d #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #6
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #12 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf7:u #0
)text" },
    { "import i32 x10 -> funcref",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #4
RestoreInstanceContext vg6:u
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #12 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)text" },
    { "import i32 x10 -> i32 i64 f32 f64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrX vg4:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg5:d vg4:u vg3:u #0 #5
OrrX vg6:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg5:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d vg8:d vf9:d vf10:d #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1 #2 #3
RestoreInstanceContext vg6:u
LdrX vg11:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #12 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u vg8:u vf9:u vf10:u
)text" },
    { "import i32 x10 -> i32 i32 i32",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
OrrX vg7:d pg32:u pg27:u
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg8:d pg31:u #16 #0
CallDispatched vg6:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg8:u ?6 vg9:d vg10:d #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
LdrX vg11:d [pg31,-,s1,x0,f0,c-,16]
RestoreInstanceContext vg7:u
LdrX vg12:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #12 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
StrX vg11:u [vg0,-,s1,x0,f0,c-,0]
Return vg9:u vg10:u #0 #0
)text" },
    { "import i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrX vg5:d [pg28,-,s1,x0,f0,c-,56]
AddShiftedX vg6:d vg5:u vg4:u #0 #5
OrrX vg7:d pg32:u pg27:u
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg8:d pg31:u #16 #0
CallDispatched vg6:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg8:u ?6 vg11:d vg12:d vf9:d vf10:d #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #2 #6 #3 #6 #1 #4 #0 #1
LdrD vf13:d [pg31,-,s1,x0,f0,c-,16]
LdrQ vf14:d [pg31,-,s1,x0,f0,c-,32]
LdrX vg15:d [pg31,-,s1,x0,f0,c-,48]
LdrX vg16:d [pg31,-,s1,x0,f0,c-,56]
RestoreInstanceContext vg7:u
LdrX vg17:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg18:d vg19:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg20:d vg19:u #1 #0
AddImmediateX vg21:d vg18:u #12 #0
StpX vg21:u vg20:u [pg28,-,s1,x0,f0,c-,16]
StrD vf13:u [vg0,-,s1,x0,f0,c-,0]
StrQ vf14:u [vg0,-,s1,x0,f0,c-,16]
StrX vg15:u [vg0,-,s1,x0,f0,c-,32]
StrX vg16:u [vg0,-,s1,x0,f0,c-,40]
Return vg11:u vg12:u vf9:u vf10:u
)text" },
    { "indirect i32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #1 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #4 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #7 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #10 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #9 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #12 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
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
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #20 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #23 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i64 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #1 #1 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #4 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i64 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #7 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #10 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i64 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #9 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #12 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i64 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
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
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #20 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #23 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f32 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #1 #2 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #4 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f32 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg14:d #0 #0 #0 #7 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #10 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f32 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg14:d #0 #0 #0 #9 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #12 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f32 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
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
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg14:d #0 #0 #0 #20 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #23 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f64 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #1 #3 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #4 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f64 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg14:d #0 #0 #0 #7 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #10 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f64 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg14:d #0 #0 #0 #9 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #12 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect f64 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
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
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg14:d #0 #0 #0 #20 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #23 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect v128 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect v128 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #1 #6 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #4 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect v128 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg14:d #0 #0 #0 #7 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #10 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect v128 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg14:d #0 #0 #0 #9 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #12 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect v128 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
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
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg14:d #0 #0 #0 #20 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #23 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect funcref x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #0 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect funcref x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #1 #4 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #4 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect funcref x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #7 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #10 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect funcref x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #9 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #12 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect funcref x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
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
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #20 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #23 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x10 -> ",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
RestoreInstanceContext vg13:u
LdrX vg14:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg15:d vg16:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg17:d vg16:u #1 #0
AddImmediateX vg18:d vg15:u #13 #0
StpX vg18:u vg17:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "indirect i32 x10 -> i32",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #13 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x10 -> f64",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf14:d #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #3
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #13 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf14:u #0
)text" },
    { "indirect i32 x10 -> v128",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf14:d #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #6
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #13 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf14:u #0
)text" },
    { "indirect i32 x10 -> funcref",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #4
RestoreInstanceContext vg13:u
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #13 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u #0 #0 #0
)text" },
    { "indirect i32 x10 -> i32 i64 f32 f64",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #0 #0
LdrX vg3:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg2:u
SubsX pg32:d vg6:u vg5:u
TrapIfSubject #2 #6 vg6:u
AddShiftedX vg7:d vg4:u vg6:u #0 #4
CselX vg8:d vg7:u pg32:u #3
LdurX vg9:d [vg8,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg9:u #7 vg2:u #0
LdrW vg10:d [vg9,-,s1,x0,f0,c-,16]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsW pg32:d vg10:u vg12:u
TrapIf #1 #8
OrrX vg13:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg9:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg14:d vg15:d vf16:d vf17:d #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1 #2 #3
RestoreInstanceContext vg13:u
LdrX vg18:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg19:d vg20:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg21:d vg20:u #1 #0
AddImmediateX vg22:d vg19:u #13 #0
StpX vg22:u vg21:u [pg28,-,s1,x0,f0,c-,16]
Return vg14:u vg15:u vf16:u vf17:u
)text" },
    { "indirect i32 x10 -> i32 i32 i32",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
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
OrrX vg14:d pg32:u pg27:u
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg15:d pg31:u #16 #0
CallDispatched vg10:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg15:u ?6 vg16:d vg17:d #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
LdrX vg18:d [pg31,-,s1,x0,f0,c-,16]
RestoreInstanceContext vg14:u
LdrX vg19:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg20:d vg21:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg22:d vg21:u #1 #0
AddImmediateX vg23:d vg20:u #13 #0
StpX vg23:u vg22:u [pg28,-,s1,x0,f0,c-,16]
StrX vg18:u [vg0,-,s1,x0,f0,c-,0]
Return vg16:u vg17:u #0 #0
)text" },
    { "indirect i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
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
OrrX vg14:d pg32:u pg27:u
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg15:d pg31:u #16 #0
CallDispatched vg10:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg15:u ?6 vg18:d vg19:d vf16:d vf17:d #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #2 #6 #3 #6 #1 #4 #0 #1
LdrD vf20:d [pg31,-,s1,x0,f0,c-,16]
LdrQ vf21:d [pg31,-,s1,x0,f0,c-,32]
LdrX vg22:d [pg31,-,s1,x0,f0,c-,48]
LdrX vg23:d [pg31,-,s1,x0,f0,c-,56]
RestoreInstanceContext vg14:u
LdrX vg24:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg25:d vg26:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg27:d vg26:u #1 #0
AddImmediateX vg28:d vg25:u #13 #0
StpX vg28:u vg27:u [pg28,-,s1,x0,f0,c-,16]
StrD vf20:u [vg0,-,s1,x0,f0,c-,0]
StrQ vf21:u [vg0,-,s1,x0,f0,c-,16]
StrX vg22:u [vg0,-,s1,x0,f0,c-,32]
StrX vg23:u [vg0,-,s1,x0,f0,c-,40]
Return vg18:u vg19:u vf16:u vf17:u
)text" },
    { "reference i32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #3 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #7 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #10 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #9 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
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
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #20 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #23 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #3 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i64 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #1 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i64 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #7 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #10 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i64 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #9 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i64 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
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
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #20 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #23 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f32 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #3 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f32 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #2 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f32 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg12:d #0 #0 #0 #7 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #10 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f32 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg12:d #0 #0 #0 #9 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f32 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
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
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg12:d #0 #0 #0 #20 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #2 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #23 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f64 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #3 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f64 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #3 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f64 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg12:d #0 #0 #0 #7 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #10 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f64 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrD vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg12:d #0 #0 #0 #9 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference f64 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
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
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg12:d #0 #0 #0 #20 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #3 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #23 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference v128 x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #3 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference v128 x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #6 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference v128 x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 #0 ?6 vg12:d #0 #0 #0 #7 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #10 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference v128 x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrQ vf1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg12:d #0 #0 #0 #9 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference v128 x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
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
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u vf1:u #0 ?6 vg12:d #0 #0 #0 #20 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #6 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #23 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference funcref x0 -> i64",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #3 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference funcref x1 -> i64",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #1 #4 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #4 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference funcref x7 -> i64",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #7 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #10 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference funcref x9 -> i64",
      R"text(Entry #1 #1 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #9 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #12 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference funcref x20 -> i64",
      R"text(Entry #1 #1 #23
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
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
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #20 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #4 #1
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #23 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x10 -> ",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
RestoreInstanceContext vg11:u
LdrX vg12:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #13 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "reference i32 x10 -> i32",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #13 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x10 -> f64",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf12:d #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #3
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #13 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf12:u #0
)text" },
    { "reference i32 x10 -> v128",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 vf12:d #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #6
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #13 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 vf12:u #0
)text" },
    { "reference i32 x10 -> funcref",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #4
RestoreInstanceContext vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #13 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)text" },
    { "reference i32 x10 -> i32 i64 f32 f64",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg3:d [vg2,-,s1,x0,f0,c-,4]
MoveConstant vg4:d #1 #1
OrrShiftedX vg5:d vg4:u vg3:u #0 #32
LdrX vg6:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg7:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg5:u #255
TrapIf #0 #9
UbfmX vg8:d vg5:u #32 #63
AddShiftedX vg9:d vg6:u vg8:u #0 #5
SubsX pg32:d vg8:u vg7:u
CselX vg10:d vg9:u pg32:u #3
OrrX vg11:d pg32:u pg27:u
StrX vg1:u [pg31,-,s1,x0,f0,c-,0]
StrX vg1:u [pg31,-,s1,x0,f0,c-,8]
CallDispatched vg10:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u vg1:u #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d vg13:d vf14:d vf15:d #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #1 #2 #3
RestoreInstanceContext vg11:u
LdrX vg16:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg17:d vg18:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg19:d vg18:u #1 #0
AddImmediateX vg20:d vg17:u #13 #0
StpX vg20:u vg19:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u vg13:u vf14:u vf15:u
)text" },
    { "reference i32 x10 -> i32 i32 i32",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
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
OrrX vg12:d pg32:u pg27:u
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg13:d pg31:u #16 #0
CallDispatched vg11:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg13:u ?6 vg14:d vg15:d #0 #0 #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0
LdrX vg16:d [pg31,-,s1,x0,f0,c-,16]
RestoreInstanceContext vg12:u
LdrX vg17:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg18:d vg19:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg20:d vg19:u #1 #0
AddImmediateX vg21:d vg18:u #13 #0
StpX vg21:u vg20:u [pg28,-,s1,x0,f0,c-,16]
StrX vg16:u [vg0,-,s1,x0,f0,c-,0]
Return vg14:u vg15:u #0 #0
)text" },
    { "reference i32 x10 -> f32 v128 f64 v128 i64 funcref i32 i64",
      R"text(Entry #1 #1 #13
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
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
OrrX vg12:d pg32:u pg27:u
StrX vg2:u [pg31,-,s1,x0,f0,c-,0]
StrX vg2:u [pg31,-,s1,x0,f0,c-,8]
AddImmediateX vg13:d pg31:u #16 #0
CallDispatched vg11:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u vg2:u #0 #0 #0 #0 #0 #0 #0 #0 vg13:u ?6 vg16:d vg17:d vf14:d vf15:d #10 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #2 #6 #3 #6 #1 #4 #0 #1
LdrD vf18:d [pg31,-,s1,x0,f0,c-,16]
LdrQ vf19:d [pg31,-,s1,x0,f0,c-,32]
LdrX vg20:d [pg31,-,s1,x0,f0,c-,48]
LdrX vg21:d [pg31,-,s1,x0,f0,c-,56]
RestoreInstanceContext vg12:u
LdrX vg22:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg23:d vg24:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg25:d vg24:u #1 #0
AddImmediateX vg26:d vg23:u #13 #0
StpX vg26:u vg25:u [pg28,-,s1,x0,f0,c-,16]
StrD vf18:u [vg0,-,s1,x0,f0,c-,0]
StrQ vf19:u [vg0,-,s1,x0,f0,c-,16]
StrX vg20:u [vg0,-,s1,x0,f0,c-,32]
StrX vg21:u [vg0,-,s1,x0,f0,c-,40]
Return vg16:u vg17:u vf14:u vf15:u
)text" },
    { "stub with a result",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg5:d #0 #0
OrrW vg6:d pg32:u vg1:u
StrX vg0:u [pg28,-,s1,x0,f0,c-,8]
OrrX vg7:d pg32:u pg28:u
OrrX vg8:d pg32:u pg27:u
CallStub #1 vg7:u vg8:u vg5:u vg6:u #0 #0 #0 #0 ?6 vg9:d vg10:d
TrapIfPending vg9:u
LdrX vg11:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg12:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [vg12,-,s1,x0,f0,c-,0]
OrrW vg15:d pg32:u vg10:u
LdpX vg16:d vg17:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg18:d vg17:u #1 #0
AddImmediateX vg19:d vg16:u #3 #0
StpX vg19:u vg18:u [pg28,-,s1,x0,f0,c-,16]
Return vg15:u #0 #0 #0
)text" },
    { "stub without a result",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
MoveConstant vg2:d #768 #1
MoveConstant vg3:d #0 #0
OrrW vg4:d pg32:u vg1:u
OrrW vg5:d pg32:u vg1:u
StrX vg0:u [pg28,-,s1,x0,f0,c-,8]
OrrX vg6:d pg32:u pg28:u
OrrX vg7:d pg32:u pg27:u
CallStub #7 vg6:u vg7:u vg3:u vg4:u vg2:u vg5:u #0 #0 ?6 vg8:d vg9:d
TrapIfPending vg8:u
LdrX vg10:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #5 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "return ",
      R"text(Entry #1 #2 #1
OrrX vg0:d pg32:u pg15:u
B L1
Return #0 #0 #0 #0
)text" },
    { "return i32",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Return vg1:u #0 #0 #0
)text" },
    { "return f64",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
B L1
Return #0 #0 vf1:u #0
)text" },
    { "return v128",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B L1
Return #0 #0 vf1:u #0
)text" },
    { "return funcref",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Return vg1:u #0 #0 #0
)text" },
    { "return i32 i64 f32 f64",
      R"text(Entry #1 #2 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
FmovD vf3:d pf0:u
FmovD vf4:d pf1:u
B L1
Return vg1:u vg2:u vf3:u vf4:u
)text" },
    { "return i32 i32 i32",
      R"text(Entry #1 #2 #7
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
OrrX vg4:d pg32:u pg2:u
B L1
StrX vg4:u [vg0,-,s1,x0,f0,c-,0]
Return vg2:u vg3:u #0 #0
)text" },
    { "return f32 v128 f64 v128 i64 funcref i32 i64",
      R"text(Entry #1 #2 #17
OrrX vg0:d pg32:u pg8:u
OrrX vg1:d pg32:u pg15:u
FmovD vf2:d pf0:u
OrrSixteenBytes vf3:d pf1:u pf1:u
FmovD vf4:d pf2:u
OrrSixteenBytes vf5:d pf3:u pf3:u
OrrX vg6:d pg32:u pg0:u
OrrX vg7:d pg32:u pg1:u
OrrX vg8:d pg32:u pg2:u
OrrX vg9:d pg32:u pg3:u
B L1
StrD vf4:u [vg0,-,s1,x0,f0,c-,0]
StrQ vf5:u [vg0,-,s1,x0,f0,c-,16]
StrX vg8:u [vg0,-,s1,x0,f0,c-,32]
StrX vg9:u [vg0,-,s1,x0,f0,c-,40]
Return vg6:u vg7:u vf2:u vf3:u
)text" },
// clang-format on
