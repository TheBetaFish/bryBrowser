// SPDX-License-Identifier: 0BSD
// What the language itself must do. Every line is one check.
let bad = 0, count = 0;
function is(got, want, what) {
	count++;
	if (Object.is(got, want))
		return;
	bad++;
	console.log("wrong: " + what + ": " + String(got) + ", not " + String(want));
}
const j = JSON.stringify;
const fails = (f, type, what) => {
	try { f(); } catch (e) { is(e.constructor, type, what); return; }
	is("nothing", "an error", what);
};

is(0.1 + 0.2, 0.30000000000000004, "sum");
is((25).toString(2), "11001", "binary");
is((1e21).toString() + (1.005).toFixed(2) + (123.456).toPrecision(4), "1e+211.00123.5", "numbers as text");
is(2n ** 100n % 97n, 16n, "large numbers");
is(-7 % 3, -1, "remainder");
is(Object.is(-0, 0), false, "minus zero");
is(1 / Math.max(-0, 0), Infinity, "largest zero");
is(parseInt("0x1f") + parseFloat("3.5abc"), 34.5, "reading numbers");
is([3, 1, 2].sort().concat([[4]]).flat().join(), "1,2,3,4", "arrays");
is([1, 2, 3].at(-1) + [1, 2, 3].findLast((x) => x < 3), 5, "ends of arrays");
is(j([..."a\u{1f600}b"]), '["a","\u{1f600}","b"]', "letters outside the first 65536");
is("a-b-c".replace(/-(\w)/g, (m, c) => c.toUpperCase()), "aBC", "replace");
is(j("2020-05-06".match(/(?<y>\d+)-(?<m>\d+)/).groups), '{"y":"2020","m":"05"}', "named groups");
is("aBc".replace(/(?<=a)b/i, "_"), "a_c", "looking back");
is("x".padStart(3, "ab") + "abc".at(-1) + " y ".trim(), "abxcy", "text");
is(j("a,b,,c".split(",", 3)), '["a","b",""]', "split");
is("\u00e9".normalize("NFD").length, 2, "normalize");
is("STRASSE".toLowerCase() + "stra\u00dfe".toUpperCase(), "strasseSTRASSE", "case");
is(j({ a: [1, { b: undefined }], c: () => 1, d: null, e: NaN }), '{"a":[1,{}],"d":null,"e":null}', "JSON");
is(j(JSON.parse('{"a":[1,2,{"b":"\\u0041"}]}', (k, v) => k === "b" ? v + "!" : v)), '{"a":[1,2,{"b":"A!"}]}', "reading JSON");
fails(() => JSON.parse("{a:1}"), SyntaxError, "bad JSON");
fails(() => null.x, TypeError, "nothing has no properties");
fails(() => unknown_name, ReferenceError, "unknown name");
fails(() => { const c = 1; c = 2; }, TypeError, "constants");
fails(() => { later; let later = 1; }, ReferenceError, "too early");
fails(() => new Function("return ("), SyntaxError, "syntax");
fails(() => { (function f() { f(); })(); }, RangeError, "endless calls");
fails(() => { const a = []; a[0] = a; j(a); }, TypeError, "circles");

{
	const { a, b: { c = 5 } = {}, ...rest } = { a: 1, d: 2, e: 3 };
	const [x, , y = 9, ...z] = [1, 2, undefined, 4, 5];
	is(j([a, c, rest, x, y, z]), '[1,5,{"d":2,"e":3},1,9,[4,5]]', "taking apart");
}
{
	class A {
		#x = 1;
		static count = 0;
		static { A.count = 10; }
		get x() { return this.#x; }
		set x(v) { this.#x = v * 2; }
		static has(o) { return #x in o; }
		m(...a) { return a.length; }
		get #hidden() { return false; }
		logic() { return this.#hidden &&= 5; }
	}
	class B extends A {
		constructor() { super(); this.y = super.x + 1; }
		m(...a) { return super.m(...a) + 10; }
		get [Symbol.toStringTag]() { return "Bee"; }
		[1.5]() { return 7; }
	}
	const b = new B();
	b.x = 4;
	is(j([b.x, b.y, b.m(1, 2), A.count, A.has(b), A.has({}), b.logic(), b[1.5]()]), "[8,2,12,10,true,false,false,7]", "classes");
	is(String(b), "[object Bee]", "class as text");
	fails(() => A(), TypeError, "a class isn't called");
}
{
	const seen = [];
	function* g() {
		try {
			seen.push(yield 1);
			yield* [2, 3];
		} finally {
			seen.push("end");
		}
	}
	const i = g();
	i.next();
	seen.push(i.next("hi").value);
	i.return();
	is(j(seen), '["hi",2,"end"]', "generators");
	is([...g()].length, 3, "spread");
	is(Iterator.from(g()).map((x) => (x || 0) * 2).take(2).toArray().join(), "2,4", "steps");
}
{
	const seen = [];
	outer: for (let i = 0; i < 3; i++)
		for (let k = 0; k < 3; k++) {
			if (k === 1)
				continue outer;
			if (i === 2)
				break outer;
			seen.push(() => i * 10 + k);
		}
	is(seen.map((f) => f()).join(), "0,10", "loops with their own variables");
	const f = () => { try { return "a"; } finally { seen.length = 0; } };
	is(f() + seen.length, "a0", "finally");
	const s = (x) => { switch (x) { case 1: return "one"; default: return "?"; case 2: return "two"; } };
	is(s(1) + s(2) + s(3), "onetwo?", "switch");
}
{
	const m = new Map([[NaN, 1], ["a", 2]]), seen = [];
	for (const [k] of m) {
		seen.push(k);
		m.delete(k);
		if (seen.length < 4)
			m.set("n" + seen.length, 0);
	}
	is(seen.join(), "NaN,a,n1,n2,n3", "a map that changes meanwhile");
	is([...new Set([1, 2, 3]).intersection(new Set([2, 3, 4]))].join(), "2,3", "sets");
	is(j(Object.groupBy([1, 2, 3], (x) => x % 2 ? "odd" : "even")), '{"odd":[1,3],"even":[2]}', "groups");
}
{
	const log = [];
	const p = new Proxy({ a: 1 }, {
		get: (t, k, r) => (log.push(k), Reflect.get(t, k, r)),
		has: () => true,
	});
	is(p.a + ("zzz" in p) + log.join(), "2a", "proxies");
	const o = { get x() { return this.y; }, set x(v) { this.y = v; }, __proto__: { z: 3 } };
	o.x = 5;
	is(o.x + o.z, 8, "accessors");
	is(Object.getOwnPropertyDescriptor({ get q() { return 1; } }, "q").set, undefined, "only a getter");
	Object.freeze(o);
	fails(() => { "use strict"; o.y = 1; }, TypeError, "frozen");
	const keys = [];
	for (const k in { b: 1, 2: 1, a: 1, 1: 1, __proto__: { c: 1 } })
		keys.push(k);
	is(keys.join(), "1,2,b,a,c", "order of names");
	is((function () { return this === undefined; }).bind()(), false, "bound to nothing");
}
{
	const b = new Uint8Array([1, 2, 300, 4]).buffer, v = new DataView(b);
	is(v.getUint16(0) + v.getUint16(2, true) + new Int32Array(b).length, 258 + 44 + 1024 + 1, "bytes");
	is(new Uint8ClampedArray([300, -5, 1.5]).join(), "255,0,2", "clamped bytes");
	is(new Float64Array([3, NaN, -1]).sort().join(), "-1,3,NaN", "sorted numbers");
}
{
	const d = new Date(Date.UTC(2024, 1, 29, 12, 30, 15, 7));
	is(d.toISOString() + d.getUTCDay(), "2024-02-29T12:30:15.007Z4", "dates");
	is(Date.parse("Thu, 29 Feb 2024 12:30:15 GMT") - Date.parse("2024-02-29T12:30:15Z"), 0, "reading dates");
	is(new Date(NaN).getTime(), NaN, "no date");
	is(new Date(2024, 0, 31, 5).getMonth() + new Date(2024, 1, 31).getDate(), 2, "days that don't exist");
}
{
	// Memory that nobody holds is used again.
	const w = new WeakRef({});
	let keep = [];
	for (let i = 0; i < 300000; i++)
		keep[i % 1000] = { i, s: "text" + i, a: [i] };
	is(keep.every((x) => x.a[0] === x.i && x.s === "text" + x.i), true, "memory");
}

// eval() sees what's around it; called by another name, it doesn't.
is((function (a) { let b = 2; return eval("a + b + arguments.length"); })(1), 4, "eval sees variables");
is((function () { var f = eval("[function () { return late }]")[0], late = 7; return f(); })(), 7, "eval keeps them");
is((function () { let x = 1; eval("x = 5; let y = 6; x += y"); return x + typeof y; })(), "11undefined", "eval changes them");
is((function () { return (() => eval("this.k"))(); }).call({ k: 3 }), 3, "eval has this");
is(new class { #p = 4; get() { return eval("this.#p"); } }().get(), 4, "eval has private fields");
is((function () { var hid = 1; return (0, eval)("typeof hid"); })(), "undefined", "eval by another name");
is((function () { "use strict"; eval("var no = 1"); return typeof no; })(), "undefined", "strict eval");
is([0, 1, 2].map((i) => { let k = i; return eval("() => k"); }).map((f) => f()).join(), "0,1,2", "eval in a loop");
fails(() => { eval("late2"); let late2; }, ReferenceError, "eval too early");
fails(() => eval("return 1"), SyntaxError, "eval with return");
fails(() => { const c = 1; eval("c = 2"); }, TypeError, "eval and const");
is((0, eval)("let once = 1; once") + (0, eval)("let once = 2; once"), 3, "eval has its own let");

is("\u00e9a\u0300".normalize("NFD").replace(/\p{Diacritic}/gu, ""), "ea", "accents");
is([..."a,\u200b\u201c."].map((c) => +/\p{DI}/u.test(c) + 2 * /\p{Term}/u.test(c) + 4 * /\p{QMark}/u.test(c)).join(), "0,2,1,4,2", "small properties");
is("a1. \u0301\u0e01".replace(/\p{sc=Zyyy}/gu, "x") + /\p{Script=Inherited}/u.test("\u0301"), "axxx\u0301\u0e01true", "common letters");
is([/^\p{Script=Adlam}\p{sc=Lina}\p{Script=Phags_Pa}$/u.test("\u{1e900}\u{10600}\ua840"), /\p{Script=Garay}/u.test("a")].join(), "true,false", "rare letters");

const inside = { a() { return 1; }, b: 2 }, given = {};
for (const k in inside)
	Object.defineProperty(given, k, { get: ((k) => inside[k]).bind(null, k), enumerable: true });
is([1, 2, 3].map(() => typeof given.a + given.b + given.a()).join(), "function21,function21,function21", "a bound getter, more than once");

const order = [];
/* Long chains, once much has been thrown away */
{
	let last = null, text = "", next = {}, n = 0, keep = null;
	const first = next, weak = new WeakMap();

	for (let i = 0; i < 100000; i++) {
		last = { last, i };
		text += "ab"[i & 1];
		if (i < 1000) {
			weak.set(next, next = { i });
			keep = next;
		}
	}
	for (let i = 0; i < 700000; i++)
		({ a: [i] });
	for (let p = last; p; p = p.last)
		n += p.i;
	for (let p = weak.get(first); p; p = weak.get(p))
		n++;
	for (let i = 0; i < text.length; i++)
		n += text.charCodeAt(i);
	is(n + " " + keep.i, 4999950000 + 1000 + 9750000 + " 999", "chains");
}
/* The quick ways, and where they end */
{
	const a = new Int16Array(3), get = { get a() { return 7; }, b: 2 };

	a[0] = 70000;
	a[1] = -1.9;
	a[7] = 5;
	is([a[0], a[1], a[7], a[-1], a["-0"], a[0.5]].join(), "4464,-1,,,,",
	    "numbers in a row");
	is(JSON.stringify({ x: 0, ...get, ...[5], ...null, ..."hi" }),
	    '{"0":"h","1":"i","x":0,"a":7,"b":2}', "...");
	is([5e-324, 1e21, 0.1 + 0.2, 1.005, -1234.5678, 1e-7].join(),
	    "5e-324,1e+21,0.30000000000000004,1.005,-1234.5678,1e-7", "digits");
	is(JSON.stringify(JSON.parse('{"a":1,"a":2,"1":5,"b":-1.5e-3}')),
	    '{"1":5,"a":2,"b":-0.0015}', "JSON");
	is((function (a, ...r) { r.push(9); return r + "/" + arguments.length; })(
	    ...[1, 2], ...new Set([3])), "2,3,9/3", "arguments");
}

{
	/* Many kinds of objects, which are found again, also after some of them
	 * are gone */
	const all = [];

	for (let round = 0; round < 3; round++) {
		for (let i = 0; i < 300; i++) {
			const o = { };

			o["key" + i] = i;
			o["key" + (i * 7 % 300)] = round;
			o.end = i + round;
			if (i % 3 === round)
				all.push(o);
		}
		if (typeof $262 === "object")
			$262.gc();
	}
	is(all.length + " " + all.every((o, i) => {
		const n = o.end - Math.floor(i / 100);

		return Object.keys(o).length === (n * 7 % 300 === n ? 2 : 3) &&
		    o["key" + n * 7 % 300] === Math.floor(i / 100);
	}), "300 true", "many shapes");
}

// Functions that are only compiled when they run. They have to be a bit long
// for that, which is what the texts with "some" are for.
{
	const some = "some text that makes it long enough to be put off, and more ";
	let late = 1;
	const fixed = 2;
	const fails = (f) => { try { f(); } catch (e) { return e.name; } return "no"; };

	function outer(a, { b = 5, ...rest } = {}, ...more) {
		const all = [some.length > 9, some.length > 9, some.length > 9];
		const arrow = (x) => [this.me, arguments.length, new.target === undefined, a + x, all.length, some.length > 99];
		function inner(n) { return n === 0 ? [a, b, rest.c, more.length, some.length > 99, late] : inner(n - 1); }
		a++;
		return [arrow(10), inner(3)].join();
	}
	is(outer.length + outer.name, "1outer", "put off: what it's like");
	is(outer.call({ me: "I" }, 1, { c: 7 }, 8, 9), "I,4,true,12,3,false,2,5,7,2,false,1", "put off: what's around");
	is(outer.toString().slice(0, 16) + outer.toString().length, "function outer(a393", "put off: its text");
	const again = function self(n) { self = 4; return n > 0 && some.length > 0 && some !== "x" ? self(n - 1) + 1 : typeof self + some.length * 0; };
	is(again(2), "function011", "put off: its own name");
	is(fails(() => { fixed = some + some + some + "a constant can't be set to anything else than what it has been from the start"; }), "TypeError", "put off: a constant");
	is(fails(function () { "use strict"; notThere = some + some + some + "and so this is a mistake in strict code, where it isn't in other code"; }), "ReferenceError", "put off: strict");
	is(fails(() => { const s = some + some + some + some + "here it's used before it's there, which can't be"; return soon + s; }), "ReferenceError", "put off: too soon");
	const soon = 3;
	const [get, set] = [() => [late, soon, some.length > 0, some.length > 1, some.length > 2, some.length > 3, 1], (x) => { late = x; return some.length > 0 && some.length > 1 && some.length > 2 && some.length > 3 && x; }];
	set(6);
	is(get().join(), "6,3,true,true,true,true,1", "put off: two with the same");
	class Base { hi(x) { return "hi " + x + (some.length > 0 && some.length > 1 && some.length > 2 && some.length > 3 && some.length > 4); } }
	class More extends Base {
		#own = 4;
		constructor() { super(); this.f = () => [this.#own, new.target === More, some.length > 0, some.length > 1, some.length > 2, some.length > 3]; }
		hi(x) { const g = () => super.hi(x) + [some.length > 0, some.length > 1, some.length > 2, some.length > 3, some.length > 4, More.name]; return g(); }
		get own() { if (some.length > 0 && some.length > 1 && some.length > 2 && some.length > 3 && some.length > 4) return this.#own; }
	}
	const m = new More();
	is(m.f().join() + m.hi(1) + m.own, "4,true,true,true,true,truehi 1truetrue,true,true,true,true,More4", "put off: in a class");
	function* steps(n) { for (let i = 0; i < n; i++) { const f = () => [i, n, some.length > 0, some.length > 1, some.length > 2, some.length > 3, 1]; yield f; } }
	is([...steps(2)].map((f) => f().slice(0, 2)).join(), "0,2,1,2", "put off: a generator");
	function sees(x) { const hidden = some.length * 0 + 5, f = (t) => { const y = 1; return eval(t); }; return [f("x + y + hidden"), some.length > 0, some.length > 1].join(); }
	is(sees(3), "9,true,true", "put off: eval");
	const withs = new Function("o", "with (o) { var f = function () { return [a, typeof b, 'long enough to be put off if it were not inside of a with, where it is not'].length + a; }; } return f();");
	is(withs({ a: 4 }), 7, "put off: with");
	is(((a) => { const t = `${[1, 2].map((x) => { const z = a + x; return [z, some.length > 0, some.length > 1, some.length > 2, some.length > 3][0]; })}`; return t; })(1), "2,3", "put off: in a template");
	for (let f = (x) => { return [x, some.length > 0, some.length > 1, some.length > 2, some.length > 3, some.length > 4][0]; }, i = 0; i < 1; i++)
		is(f(5), 5, "put off: in a loop's head");
	is(fails(() => new Function("return function () { let a = 1, b = 2, c = 3, d = 4; return [a, b, c, d, 'this one is wrong, and said at once']; let a; }")), "SyntaxError", "put off: still read");
}

{
	/* What's remembered for plain objects isn't true for proxies. */
	const at = (o, k) => o[k], kind = (o) => o.kind, text = (o) => o.toString, has = (o, k) => k in o;
	const p = new Proxy({}, { get: (t, k) => "P" + String(k), has: () => true });
	const got = [];

	for (let i = 0; i < 3; i++)
		for (const o of [{}, p])
			got.push(at(o, "kind"), kind(o), text(o) === Object.prototype.toString, has(o, "kind"), at(o, "to" + "String") === Object.prototype.toString);
	is(got.join(), Array(3).fill(",,true,false,true,Pkind,Pkind,false,true,false").join(), "proxies are no plain objects");
}

(async () => {
	order.push(1);
	await null;
	order.push(4);
	for await (const x of (async function* () { yield 5; yield 6; })())
		order.push(x);
	try {
		await Promise.reject(new Error("no"));
	} catch (e) {
		order.push(e.message);
	}
	order.push((await Promise.allSettled([1, Promise.reject(2)])).map((x) => x.status).join());
	order.push(await Promise.race([new Promise(() => 0), 7]));
	order.push(await Promise.any([Promise.reject(0), 8]));
	is(order.join(), "1,2,3,4,5,6,no,fulfilled,rejected,7,8", "waiting");
	if (bad > 0)
		throw new Error(bad + " of " + count + " wrong");
	console.log(count + " language checks are fine");
})();
order.push(2);
Promise.resolve().then(() => 0);
order.push(3);
