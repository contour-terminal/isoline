/* A JSON round trip: ITERATIONS rounds (the guest's global: run()'s argument) of stringifying a document of
 * 400 rows and parsing it back, folded into a checksum that every round's result enters. */
let rows = [];
for (let i = 0; i < 400; ++i) {
    rows.push({ id: i, name: "row-" + i, score: i * 1.25, tags: ["a" + (i % 7), "b" + (i % 11)],
                nested: { even: i % 2 === 0, path: [i, i >> 1, i >> 2] } });
}
let checksum = 0;
for (let round = 0; round < ITERATIONS; ++round) {
    const text = JSON.stringify({ round, rows });
    const back = JSON.parse(text);
    checksum = (checksum * 31 + text.length + back.rows[round % back.rows.length].id) % 1000000007;
    rows[round % rows.length].score += back.round;
}
print("json-roundtrip", "x" + ITERATIONS, checksum);
