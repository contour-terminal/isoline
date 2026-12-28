    { "jump of an if",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
CbnzW vg1:u L2
B L3
MoveConstant vg3:d #1 #0
B L4
MoveConstant vg2:d #2 #0
B L4
Return vg4:u #0 #0 #0
)text" },
    { "jump of a loop",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
B L2
CbzW vg1:u L3
B L4
LdrX vg7:d [pg28,-,s1,x0,f0,c-,0]
OrrX vg8:d pg32:u vg2:u
Poll vg8:ud vg7:u #1 ?6
B L2
StrX vg2:u [pg28,-,s1,x0,f0,c-,8]
LdpX vg3:d vg4:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg5:d vg4:u #1 #0
AddImmediateX vg6:d vg3:u #4 #0
StpX vg6:u vg5:u [pg28,-,s1,x0,f0,c-,16]
Return vg1:u #0 #0 #0
)text" },
    { "switch guarded",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Switch vg1:u #2 #0 L2 L3 L4
B L7
B L6
B L5
MoveConstant vg2:d #2 #0
Return vg2:u #0 #0 #0
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
MoveConstant vg4:d #3 #0
Return vg4:u #0 #0 #0
)text" },
    { "switch unguarded",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Switch vg1:u #2 #0 L2 L3 L4
B L7
B L6
B L5
MoveConstant vg2:d #2 #0
Return vg2:u #0 #0 #0
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
MoveConstant vg4:d #3 #0
Return vg4:u #0 #0 #0
)text" },
    { "switch barrier",
      R"text(Entry #1 #2 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Switch vg1:u #2 #1 L2 L3 L4
B L7
B L6
B L5
MoveConstant vg2:d #2 #0
Return vg2:u #0 #0 #0
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
MoveConstant vg4:d #3 #0
Return vg4:u #0 #0 #0
)text" },
    { "switch of shared edges",
      R"text(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
Switch vg1:u #3 #0 L2 L2 L2 L3
B L5
B L4
MoveConstant vg2:d #3 #0
Return vg2:u #0 #0 #0
MoveConstant vg3:d #1 #0
Return vg3:u #0 #0 #0
)text" },
    { "entry poll",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
AddW vg2:d vg1:u vg1:u
Return vg2:u #0 #0 #0
)text" },
