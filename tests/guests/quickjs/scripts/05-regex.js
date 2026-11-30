const re = /(\d{4})-(\d{2})-(\d{2})/g;
print("2026-11-30 and 1999-01-02".replace(re, "$3.$2.$1"));
const m = "key=value; other=thing".matchAll(/(?<k>\w+)=(?<v>\w+)/g); print([...m].map(x => x.groups.k + ":" + x.groups.v).join(","));
print(/^[\p{L}]+$/u.test("Grüße"), /(?<=\$)\d+/.exec("cost $42")[0], /a.c/s.test("a\nc"), /\bfoo\b/i.test("a FOO b"));
print("a1b22c333".split(/\d+/).join("|"), "aaa".lastIndexOf("a"), /(a+)+b/.test("aaaaaaaaaaaaaaaaaaaab"));
const sticky = /foo/y; sticky.lastIndex = 3; print(sticky.test("barfoo"), sticky.lastIndex);
let words = 0; const text = "lorem ipsum dolor sit amet ".repeat(2000); for (const _ of text.matchAll(/\w+/g)) ++words; print("words", words);
print(JSON.stringify("x-y_z".match(/[-_]/g)), /[^]/.source, new RegExp("a|b", "gi").flags);
