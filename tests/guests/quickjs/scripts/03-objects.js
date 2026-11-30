const m = new Map(); for (let i = 0; i < 10000; ++i) m.set("k" + i, i); let t = 0; for (const [k, v] of m) t += v; print("map", m.size, t);
const ws = new WeakMap(); { let k = {}; ws.set(k, 1); print("weak", ws.has(k)); }
const o = { b: 2, a: 1, 10: "x", 2: "y" }; print("keys", Object.keys(o).join(","), JSON.stringify(Object.entries(o)));
const p = new Proxy({}, { get: (t, k) => typeof k === "string" ? k.toUpperCase() : undefined }); print("proxy", p.hello);
const sym = Symbol("s"); const os = { [sym]: 1, x: 2 }; print("sym", Object.getOwnPropertySymbols(os).length, String(sym));
const frozen = Object.freeze({ a: 1 }); try { (function () { "use strict"; frozen.a = 2; })(); } catch (e) { print("frozen", e.constructor.name); }
const ta = new Float64Array(8).map((_, i) => i * 1.5); print("typed", ta.join(","), new Uint8Array(new Uint32Array([0x01020304]).buffer).join(","));
print("sort", [5, 1, 4, 10, 2].sort().join(","), [5, 1, 4, 10, 2].sort((a, b) => a - b).join(","));
