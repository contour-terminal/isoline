let keep = [];
for (let round = 0; round < 10; ++round) {
    let garbage = [];
    for (let i = 0; i < 1000; ++i) garbage.push({ id: i, tag: "o" + i, next: null, arr: [i, i + 1, i + 2] });
    for (let i = 1; i < garbage.length; ++i) garbage[i].next = garbage[i - 1];
    garbage[0].next = garbage[garbage.length - 1]; /* a cycle: only the cycle collector frees it */
    keep.push(garbage[round * 7 % garbage.length].tag);
}
print("kept", keep.length, keep.slice(0, 5).join(","));
