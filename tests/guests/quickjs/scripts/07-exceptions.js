function thrower(kind) { switch (kind) { case 0: throw new TypeError("t"); case 1: throw new RangeError("r"); case 2: throw "plain"; case 3: null.x; case 4: return f(); } }
for (let k = 0; k < 5; ++k) { try { thrower(k); } catch (e) { print(k, e instanceof Error ? e.name + ":" + e.message : typeof e + ":" + e); } }
function depth(n) { return n === 0 ? 0 : 1 + depth(n - 1); } print("depth", depth(300));
let reached = 0; try { (function r() { ++reached; r(); })(); } catch (e) { print("overflow", e.name, e.message, reached); }
let order = []; try { try { throw 1; } finally { order.push("inner finally"); } } catch (e) { order.push("caught " + e); } finally { order.push("outer"); } print(order.join(","));
class MyError extends Error { constructor(m) { super(m); this.name = "MyError"; } } try { throw new MyError("mine"); } catch (e) { print(e.name, e.message, e instanceof MyError, e instanceof Error, String(e)); }
const agg = new AggregateError([new Error("a"), new Error("b")], "both"); print(agg.errors.length, agg.message);
try { new Error("x", { cause: 42 }).cause === 42 ? print("cause ok") : print("cause bad"); } catch (e) { print("cause threw"); }
print("stack has frame", typeof new Error().stack === "string");
