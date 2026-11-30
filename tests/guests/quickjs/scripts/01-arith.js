print(1 + 2, 7 * 6, 2 ** 53, 2 ** 53 + 1, 0.1 + 0.2, 1 / 3, -0 === 0, Object.is(-0, 0));
print(Math.sqrt(2), Math.PI.toFixed(10), Math.sin(1), Math.exp(1), Math.log(10), Math.pow(1.5, 7.25));
print((123.456).toFixed(2), (0.000001234).toExponential(3), (255).toString(16), (1e21).toString(), 5e-324, Number.MAX_VALUE);
print(parseInt("0x1f"), parseFloat("3.14abc"), Number("  42  "), NaN === NaN, isNaN(0 / 0), 7 % -3, -7 % 3, 5.5 % 2);
print(123456789n * 987654321n, 2n ** 100n, (-7n) / 2n, BigInt.asUintN(64, -1n));
print(Math.imul(0x7fffffff, 3), 1 << 31, -1 >>> 0, ~5, 0xff ^ 0x0f, Math.clz32(1), Math.fround(1.1));
let s = 0; for (let i = 0; i < 10000; ++i) s += i * i % 7; print("sum", s);
