const doc = { name: "isoline", version: [0, 5, 0], nested: { ok: true, none: null, n: -1.5e-7, s: "q\"uote\n\u0001" }, list: Array.from({ length: 5 }, (_, i) => ({ i, sq: i * i })) };
const text = JSON.stringify(doc); print(text);
print(JSON.stringify(doc, null, 2).split("\n").length, JSON.stringify(JSON.parse(text)) === text);
print(JSON.stringify({ d: new Date(0), u: undefined, f() {}, big: 1e300, inf: Infinity }), JSON.stringify([undefined, () => 1]));
print(JSON.parse('{"a":[1,2,{"b":"c"}]}', (k, v) => typeof v === "number" ? v * 10 : v).a.join(","));
try { JSON.parse("{bad}"); } catch (e) { print("parse error", e.name); }
const toj = { toJSON() { return "custom"; } }; print(JSON.stringify({ toj }));
