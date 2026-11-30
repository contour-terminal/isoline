function counter() { let n = 0; return { inc: () => ++n, get: () => n }; }
const c = counter(); for (let i = 0; i < 10; ++i) c.inc(); print("counter", c.get());
const adders = []; for (let i = 0; i < 5; ++i) adders.push(x => x + i); print("adders", adders.map(f => f(10)).join(","));
const compose = (...fs) => x => fs.reduceRight((v, f) => f(v), x);
print("compose", compose(x => x * 2, x => x + 3)(4));
function* fib() { let [a, b] = [0, 1]; for (;;) { yield a; [a, b] = [b, a + b]; } }
const out = []; for (const v of fib()) { if (v > 1000) break; out.push(v); } print("fib", out.join(" "));
const memo = (f, cache = new Map()) => n => cache.has(n) ? cache.get(n) : (cache.set(n, f(n)), cache.get(n));
const fact = memo(n => n <= 1 ? 1n : BigInt(n) * fact(n - 1)); print("fact30", fact(30));
class Animal { #name; constructor(n) { this.#name = n; } speak() { return `${this.#name} makes a sound`; } static kind() { return "animal"; } }
class Dog extends Animal { speak() { return super.speak() + " (woof)"; } }
print(new Dog("Rex").speak(), Dog.kind());
let log = []; Promise.resolve(1).then(v => log.push("then " + v)); (async () => { await null; log.push("async"); })();
log.push("sync"); Promise.resolve().then(() => Promise.resolve()).then(() => print("microtasks", log.join("|")));
