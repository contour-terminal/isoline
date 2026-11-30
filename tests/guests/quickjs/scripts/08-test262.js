/* test262 harness style: assert, assert.sameValue, assert.throws, Test262Error. */
function Test262Error(message) { this.message = message || ""; }
Test262Error.prototype.toString = function () { return "Test262Error: " + this.message; };
function assert(v, m) { if (v !== true) throw new Test262Error("Expected true but got " + String(v) + (m ? ": " + m : "")); }
assert.sameValue = function (a, e, m) { if (!(a === e ? a !== 0 || 1 / a === 1 / e : a !== a && e !== e)) throw new Test262Error(`Expected SameValue(«${String(a)}», «${String(e)}») to be true` + (m ? ": " + m : "")); };
assert.throws = function (C, f, m) { try { f(); } catch (e) { if (e.constructor !== C) throw new Test262Error("wrong error " + e.constructor.name); return; } throw new Test262Error("no throw" + (m ? ": " + m : "")); };
let passed = 0, failed = 0; const cases = {
    "Array.prototype.flat": () => assert.sameValue([1, [2, [3, [4]]]].flat(Infinity).join(), "1,2,3,4"),
    "Array.prototype.at": () => { assert.sameValue([1, 2, 3].at(-1), 3); assert.sameValue([].at(0), undefined); },
    "Object.groupBy": () => assert.sameValue(Object.groupBy([1, 2, 3, 4], x => x % 2 ? "odd" : "even").odd.length, 2),
    "String.prototype.isWellFormed": () => { assert.sameValue("a\uD800".isWellFormed(), false); assert.sameValue("ab".isWellFormed(), true); },
    "Array.prototype.toSorted": () => { const a = [3, 1, 2]; assert.sameValue(a.toSorted().join(), "1,2,3"); assert.sameValue(a.join(), "3,1,2"); },
    "SameValue -0": () => assert.sameValue(Math.round(-0.4), -0),
    "TypeError on null property": () => assert.throws(TypeError, () => null.foo),
    "RangeError on bad length": () => assert.throws(RangeError, () => new Array(-1)),
    "SyntaxError from eval": () => assert.throws(SyntaxError, () => eval("let let = 1")),
    "Set methods": () => assert.sameValue([...new Set([1, 2, 3]).intersection(new Set([2, 3, 4]))].join(), "2,3"),
    "Iterator helpers": () => assert.sameValue([1, 2, 3, 4].values().filter(x => x % 2).map(x => x * 10).toArray().join(), "10,30"),
    "Promise.withResolvers": () => assert.sameValue(typeof Promise.withResolvers().resolve, "function"),
    "labelled continue": () => { let n = 0; outer: for (let i = 0; i < 3; ++i) for (let j = 0; j < 3; ++j) { if (j == 1) continue outer; ++n; } assert.sameValue(n, 3); },
    "Date UTC": () => assert.sameValue(new Date(Date.UTC(2020, 1, 29)).toISOString(), "2020-02-29T00:00:00.000Z"),
    "fixed clock": () => assert.sameValue(Date.now(), 1767225600000),
    "deliberate failure is reported": () => assert.sameValue(1, 2, "this case must fail"),
};
for (const [name, body] of Object.entries(cases)) { try { body(); ++passed; } catch (e) { ++failed; print("FAIL", name, String(e)); } }
print("test262-style", passed, "passed", failed, "failed");
