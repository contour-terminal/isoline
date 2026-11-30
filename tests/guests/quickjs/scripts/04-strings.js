const s = "The quick brown fox jumps over the lazy dog";
print(s.length, s.toUpperCase(), s.split(" ").reverse().join(" "));
print(s.indexOf("fox"), s.slice(-3), s.substring(4, 9), s.replaceAll("o", "0"), s.at(-1), s.padStart(50, "*").slice(0, 10));
print("ünïcödé ✓ 😀".length, [..."ünïcödé ✓ 😀"].length, "😀".codePointAt(0).toString(16), String.fromCodePoint(0x1F600));
print("é".normalize("NFD").length, "straße".toUpperCase(), "İ".toLowerCase().length, "a".localeCompare("b"));
print(encodeURIComponent("a b&c/ü"), decodeURIComponent("%E2%9C%93"), escape("ä"), btoa ? "btoa" : "");
let big = ""; for (let i = 0; i < 20000; ++i) big += String.fromCharCode(97 + i % 26); print("big", big.length, big.slice(19990));
print(`template ${1 + 1} ${[1, 2].map(x => x * 3)}`, String.raw`a\nb`, "x".repeat(5), " trim ".trim() + "|");
const tagged = (strs, ...vals) => strs.raw.join("#") + vals.join("@"); print(tagged`a${1}b${2}c`);
