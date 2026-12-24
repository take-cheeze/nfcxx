// What the lowering takes for granted, and the values that break it (run.sh, NFCAST_JS_AOT=1; the outputs are Node.js's).
// edited.js is this program with one function changed.
const out = [];
const log = (...a) => out.push(a.map(x => Object.is(x, -0) ? "-0" : typeof x === "bigint" ? x + "n" : String(x)).join(" "));

function damage(atk, def) {
  return Math.max(0, atk * 4 - def * 2);
}

// Integers that leave int32, 2^53 and the integers.
function count(from, n) {
  let i = from, steps = 0;
  while (steps < n) { i++; steps++; }
  return i;
}
log(count(0, 5), count(2147483645, 5), count(4294967294, 4), count(9007199254740990, 5), count(0.5, 3), count(-0, 0), count(-1, 1));
function stepBy(from, n) {
  let i = from | 0;
  for (let k = 0; k < n; k++) i += 1000000000;
  return i;
}
log(stepBy(0, 2), stepBy(0, 3), stepBy(0, 10), stepBy(-2147483648, 5));
function down(from, n) {
  let i = from | 0;
  while (n-- > 0) i--;
  return i;
}
log(down(3, 3), down(-2147483647, 3));

// -0
function zeros(a, b) {
  const x = a | 0, y = b | 0;
  return [x * y, -x, x % 5, (x * y) + 0, 1 / (x * y), x * 3, -(x & 7), x - x, (x & 15) * (y & 15)];
}
log(...zeros(0, -3)); log(...zeros(-5, 0)); log(...zeros(-5, 7)); log(...zeros(2147483647, 2147483647)); log(...zeros(-2147483648, -2147483648));

// Shifts and conversions.
function bits(a, b) { return [a & b, a | b, a ^ b, a << b, a >> b, a >>> b, ~a, a | 0, a >>> 0, (a >>> 0) + (b >>> 0), (a >>> 1) * 2]; }
for (const [a, b] of [[1, 31], [-1, 0], [4294967295, 33], [1e20, 5], [NaN, 3], [Infinity, 1], [-2147483649, 1], [1.9, -1.9], [true, false], ["12", "3"], [undefined, null], [{ valueOf() { return 6; } }, 1]])
  log(...bits(a, b));
try { bits(5n, 1n); } catch (e) { log(e.name); }
function big2(a, b) { return [a & b, a | b, a ^ b, a << b, a >> b, ~a, a * b - b]; }
log(...big2(5n, 1n)); log(...big2(5, 1));

// An operand of any type.
function sum(list) { let s = 0; for (let i = 0; i < list.length; i++) s += list[i]; return s; }
log(sum([1, 2, 3]), sum([1, "2", 3]), sum([1.5, null, true]), sum([1, , 2]), sum("123"), sum([]));
function mean(list) { let s = 0; for (let i = 0; i < list.length; i++) s = s - -list[i]; return s / list.length; }
log(mean([1, 2]), mean(["3", "5"]), mean([]), mean([{ valueOf: () => 4 }]));
function big(n) { let r = n, k = n; while (--k > 0) r = r * k; return r; }
log(big(5), big(25), big(5n - 0n));
function cmp(a, b) { return [a < b, a <= b, a > b, a >= b, a == b, a != b, a === b, a !== b].map(Number).join(""); }
for (const [a, b] of [[1, 2], [2, 1], [NaN, NaN], ["a", "b"], ["10", 9], [null, undefined], [null, 0], [undefined, 0], [1n, 1], [0, -0], [true, 1], [{ valueOf: () => 1 }, 1]]) log(cmp(a, b));

// Elements: arrays, holes, past the end, typed arrays of each kind, strings, objects, setters.
const kinds = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array];
function fill(a, n, v) { for (let i = 0; i < n; i++) a[i] = v * i; return a; }
function mix(a) { let h = 0; for (let i = 0; i < a.length; i++) h = (h ^ a[i]) + (a[i] >>> 3) | 0; return h; }
function put(a, i, v) { return a[i] = v; }
for (const K of kinds) { const a = fill(new K(6), 8, -77.7); log(Array.from(a), mix(a), a[-1], a[6], a[1.5], put(a, 0, 4294967297), a[0], put(a, 1, "300"), a[1], put(a, 2, undefined), a[2]); }
log(fill([], 4, 3), fill([1, , 3], 3, 2), mix([1, , 3, "4", 5000000000]), mix("1234"));
log(fill(Object.freeze([1, 2]), 2, 9), fill({}, 2, 9)[1], put("abc", 0, 1));
let seen = "";
const trap = { set 0(v) { seen += "s" + v; }, get 0() { seen += "g"; return 7; } };
log(mix({ length: 1, 0: 9 }), put(trap, 0, 5), mix(Object.assign(Object.create(trap), { length: 1 })), seen);
{ const buf = new ArrayBuffer(8, { maxByteLength: 16 }), t = new Int32Array(buf); fill(t, 4, 5); buf.resize(16); fill(t, 4, 5); log(Array.from(t), mix(t)); buf.resize(4); log(mix(t), t[1]); }

// Properties: found, moved, deleted, redefined, inherited, accessors, primitives, proxies.
function hp(o) { return o.hp; }
function hit(o, n) { "use strict"; o.hp -= n; return o.hp; }
const actor = { name: "a", hp: 10 };
log(hp(actor), hit(actor, 3), hp({ hp: 1 }), hp({ x: 1, hp: 2 }), hp(Object.create(actor)), hp("s"), hp(5), hp([]));
delete actor.name; log(hp(actor), hit(actor, 1)); delete actor.hp; log(hp(actor), hit(actor, 1));
let raw = 50;
Object.defineProperty(actor, "hp", { get() { return raw; }, set(v) { raw = v * 2; }, configurable: true }); log(hp(actor), hit(actor, 1), raw);
Object.defineProperty(actor, "hp", { value: 1, writable: false }); try { hit(actor, 1); } catch (e) { log(e.name); }
log(hp(new Proxy({ hp: 3 }, { get: (t, k) => t[k] + 100 })), hit(new Proxy({ hp: 3 }, {}), 1));
for (const x of [null, undefined]) try { hp(x); } catch (e) { log(e.name, e.message); }

// Calls, exceptions through lowered frames, finally, closures over loop variables, recursion.
function twice(f, x) { return f(f(x)); }
log(twice(x => x * 2, 3), twice(Math.sqrt, 16), damage(10, 3), damage(1, 30));
try { twice(3, 1); } catch (e) { log(e.name, e.message); }
function guarded(f, a) { let state = 1, i = 0; try { state = 2; for (i = 0; i < 5; i++) { state += i; f(i); } state = 3; } catch (e) { return [state, i, e.message]; } finally { log("finally", state, i); } return state; }
log(guarded(i => { if (i == 3) throw new Error("three"); }), guarded(() => {}));
log(guarded(i => null.x));
const fs = []; for (let i = 0; i < 3; i++) fs.push(() => i++); log(fs.map(f => f() + f()));
function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
log(fib(15));
function deep(n) { return n === 0 ? 0 : 1 + deep(n - 1); }
try { deep(1e6); log("no"); } catch (e) { log(e.name); }
function early(flag) { try { if (flag) return x; let x = 1; return x; } catch (e) { return e.name; } }
log(early(false), early(true));
function opt(o) { return [o?.a, o?.a?.b, o?.f?.(1), o ?? "none", o && 1, o || 2]; }
log(...opt(null)); log(...opt({ a: { b: 1 }, f: x => x + 1 }).slice(0, 3)); log(...opt(0));
// A script's own let and const: read and assigned, before they have a value, and a const assigned to.
function readLate() { return late; }
function writeLate(v) { late = v; return late; }
for (const f of [readLate, writeLate]) try { log(f(1)); } catch (e) { log(e.name, e.message); }
let late = 5, total = 0;
const fixedK = 3;
function addUp(n) { for (let i = 0; i < n; i++) total += i * fixedK; return total; }
function writeK(v) { fixedK = v; return fixedK; }
log(readLate(), writeLate(7), readLate(), addUp(10), addUp(3));
for (let i = 0; i < 2; i++) try { log(writeK(1)); } catch (e) { log(e.name, e.message, fixedK); }
// An array whose length cannot change takes no element past its end.
function put(a, i, v) { a[i] = v; return a.length; }
function putStrict(a, i, v) { "use strict"; a[i] = v; return a.length; }
const short = [1, 2]; Object.defineProperty(short, "length", { writable: false });
log(put([1, 2], 2, 9), put(short, 2, 9), put(short, 1, 8), short); try { log(putStrict(short, 2, 9)); } catch (e) { log(e.name); }
// Lowered functions that call lowered functions: every way to be called, and every way to leave a nest of them.
function plus(a, b) { return a + b + (this && this.k || 0); }
function Point(x) { this.x = x; }
function Odd(x) { this.x = x; return { odd: x }; }
function Prim(x) { this.x = x; return 5; }
class Base { constructor(x) { this.x = x; } get dbl() { return this.x * 2; } who() { return "base" + this.x; } }
class Derived extends Base { constructor(x) { if (x < 0) return; super(x); this.y = x + 1; } who() { return super.who() + "/" + this.y; } }
function ways(o) {
  const arrow = d => plus.call(this, d, 1) + (new.target ? 1 : 0), bound = plus.bind({ k: 100 }, 1);
  return [plus(1, 2), plus.call({ k: 10 }, 1, 2), plus.call(), plus.apply({ k: 20 }, [1, 2]), bound(2), arrow(3), new Point(4).x, new Odd(5).odd, new Prim(6).x, new Base(7).dbl, new Derived(8).who(), Math.max(1, 9, 3), Math.max.call(null, 2, 10), o.m(1), o["m"](2)];
}
log(ways.call({ k: 1000 }, { k: 5, m: plus }));
for (const f of [() => new Derived(-1), () => ways({}), () => plus.call.call(3), () => Point.call(null, 1).x, () => new (() => 1)(), () => Base(1), () => [].reduce(plus)]) try { log(f()); } catch (e) { log(e.name, e.name === "TypeError" ? "" : e.message); }
function thrower(n) { if (n === 0) throw new RangeError("bottom"); return thrower(n - 1) + 1; }
function middle(n) { try { return thrower(n); } catch (e) { return e.message + n; } finally { seen = "f" + n; } }
function outer(n) { let k = 0; for (const x of [n, n + 1, n + 70, n + 300]) { const s = middle(x); k += s.length; } return [k, seen]; }
log(outer(1), outer(100));
function nest(n, f) { return n === 0 ? f() : nest(n - 1, f) + 1; }  // the bottom needs the evaluator: a generator, an accessor, a spread, a native that calls back
const viaGet = { get g() { return nest(3, () => 40); } };
function* gen3() { yield 1; yield nest(80, () => 2); }
log(nest(5, () => viaGet.g), nest(90, () => Math.max(...gen3())), nest(200, () => [3, 1, 2].map(x => nest(x, () => x)).join("").length), nest(1000, () => 1));
function many(n) { const keep = []; for (let i = 0; i < n; i++) { const o = make(i, String(i)); if (i % 100 === 0) keep.push(o); } return keep.map(o => o.a + o.b + o.c.d).join(); }
function make(i, s) { return { a: i, b: s + "!", c: { d: [i], a: i ? 1 : 2 }, a: i + 1 }; }
log(many(500), Object.keys(make(1, "x")), JSON.stringify(make(0, "")));

// Methods found along a prototype chain, and each way for the chain to change under an instruction that knew it.
function A0() {} function B0() {} B0.prototype = Object.create(A0.prototype); class C1 extends B0 { late() { return "late"; } }
A0.prototype.m = function () { return "A"; };
for (let i = 0; i < 12; i++) { A0.prototype["a" + i] = i; B0.prototype["b" + i] = i; }
function ask(o) { let r = ""; for (let i = 0; i < 2; i++) r += o.m ? o.m() : "-"; return r; }
const c1 = new C1(), c2 = new C1(), says = [ask(c1), ask(c2)], step = f => { f(); says.push(ask(c1) + ask(c2)); };
step(() => { B0.prototype.m = () => "B"; });
step(() => { B0.prototype.m = () => "B2"; });
step(() => { c1.m = () => "own"; });
step(() => { delete c1.m; });
step(() => { delete B0.prototype.b3; });
step(() => { delete B0.prototype.m; });
step(() => { Object.defineProperty(C1.prototype, "m", { get() { return () => "get"; }, configurable: true }); });
step(() => { delete C1.prototype.m; });
step(() => { Object.setPrototypeOf(C1.prototype, { m() { return "S"; } }); });
step(() => { Reflect.setPrototypeOf(C1.prototype, { m() { return "R"; } }); });
step(() => { C1.prototype.__proto__ = { m() { return "P"; } }; });
step(() => { Object.setPrototypeOf(C1.prototype, null); });
step(() => { Object.setPrototypeOf(C1.prototype, new Proxy({}, { get: (t, k) => k === "m" ? () => "X" : undefined })); });
step(() => { Object.setPrototypeOf(C1.prototype, Object.prototype); });
step(() => { Object.prototype.m = () => "O"; });
step(() => { delete Object.prototype.m; });
step(() => { c2.__proto__ = { m: () => "two" }; });
log(says);
function statics(f) { return [f.name, f.zip, f.length]; }
class S1 { static zip() {} } class S2 extends S1 {} function plainF(a, b) {}
log(statics(S2)[1] === S1.zip, statics(S2)[0], statics(plainF), statics(Object.create(plainF)), statics(Object.create(S2))[0]);
function churn(n) {  // prototypes that die and whose memory the next ones take, laid out differently
  let r = 0;
  for (let i = 0; i < n; i++) {
    const k = i % 3, p = k === 0 ? { f() { return 1; }, a: 0 } : k === 1 ? { a: 0, b: 0, f() { return 2; } } : { a: 0 }, o = Object.create(p);
    if ((o.f ? o.f() : 0) !== (k + 1) % 3) r++;
  }
  return r;
}
log(churn(40000));
// Objects of one shape: the same instruction meets objects whose keys, prototypes and attributes went different ways.
(function () {
function px(o) { return o.p; }
function pset(o, v) { o.p = v; return o; }
function pcall(o) { return o.q(); }
function P3(a) { this.a = a; this.p = a + 1; }
P3.prototype.q = function () { return "q" + this.p; };
const same = [new P3(1), new P3(2), { a: 1, p: 5, q() { return "own"; } }, Object.assign(Object.create({ q: () => "other" }), { a: 1, p: 6 }), { p: 1, a: 2, q: () => "swapped" }];
log(same.map(px), same.map(pcall));
delete same[0].a; same[1].z = 1; same[0].a = 9;
log(same.map(px), same.map(pcall), Object.keys(same[0]), Object.keys(pset({ a: 1 }, 2)));
Object.defineProperty(same[1], "p", { get() { return "got"; }, set(v) { this.z = v; }, configurable: true });
log(px(same[1]), pset(same[1], 7).z, px(new P3(3)));
Object.defineProperty(same[1], "p", { value: 4, writable: false }); pset(same[1], 8); log(px(same[1]));
const tries = [{}, Object.freeze({}), Object.preventExtensions({ a: 1 }), Object.create({ p: 1 }), Object.create(Object.freeze({ p: 1 })), Object.create({ set p(v) { this.got = v; } }), Object.create({ get p() { return 3; } }), Object.create(new Proxy({}, { set(t, k, v, r) { return Reflect.defineProperty(r, k, { value: v + 100, configurable: true }); } })), Object.create(null), [], () => 1, new Map(), Object.create([]), Object.create(function f() {})];
for (let round = 0; round < 3; round++) log(tries.map(o => [px(pset(o, round)), Object.keys(o).length, o.got]));
function strictSet(o) { "use strict"; o.p = 1; return "set"; }
for (const o of tries.slice(1, 7)) try { log(strictSet(o)); } catch (e) { log(e.name); }
P3.prototype.fresh = 1; function fresh(o) { o.fresh = 2; return o.fresh + "" + Object.keys(o); }
log(fresh(new P3(1)), fresh(new P3(1))); Object.defineProperty(P3.prototype, "fresh", { value: 1, writable: false }); log(fresh(new P3(1)));
Object.defineProperty(P3.prototype, "fresh", { set(v) { this.hidden = v; }, configurable: true }); log(fresh(new P3(1))); delete P3.prototype.fresh; log(fresh(new P3(1)));
function grow(n) { const o = {}; for (let i = 0; i < n; i++) o["k" + i] = i; o.p = "end"; return o; }
for (const n of [3, 9, 126, 127, 128, 129, 300]) { const o = grow(n); log(px(o), px(pset(o, n)), Object.keys(o).length, o.k2, o.nope); }
function sub3(s) { return [s.length, s.charAt(1), s.nope, s.toUpperCase()]; }
log(sub3("abc")); String.prototype.nope = "yes"; log(sub3("abc")); delete String.prototype.nope; log(sub3("xyz")); String.prototype.charAt = function () { return typeof this; }; log(sub3("abc")); Number.prototype.q = function () { return this + 1; }; log(pcall(4)); try { pcall(true); } catch (e) { log(e.name); }
function alen(a) { return [a.length, a.p]; } log(alen([1, 2]), alen({ length: 7 }), alen("four"), alen(Object.create([1, 2, 3])), alen(new Int8Array(5)));
function keyed(n) { let r = 0; for (let i = 0; i < n; i++) { const o = { ["x" + i]: i, p: i }; r += o.p + (o["x" + i] === i ? 0 : 1e9); } return r; }
log(keyed(30000));
// Two regular expression literals in one function: each keeps its own program.
function patterns(s) { let n = 0; for (let i = 0; i < 3; i++) { if (/^a+$/.test(s)) n += 1; if (/b/i.test(s)) n += 10; } return n; }
log(patterns("aa"), patterns("B"), patterns("ab"), patterns("c"));
})();
// Objects made and dropped over and over: with room behind them for their properties, too little of it, and none.
(function () {
function Few9(a) { this.a = a; if (a % 7 === 0) for (let i = 0; i < 20; i++) this["m" + i] = i; }
function Late9() {} class Sub9 extends Few9 { constructor(a) { super(a); this.b = a; this.c = [a]; } }
function churn9(n) {
  let sum = 0, keep = [];
  for (let i = 0; i < n; i++) {
    const o = { x: i, y: i + 1, z: { w: i } }, p = { x: i, ...(i % 3 ? o : { q: 1 }), x: -1 }, f = new Few9(i), l = new Late9(), s = new Sub9(i);
    l.p = i; l.q = i; l.r = o; o.late = 1; o.later = 2; if (i % 5 === 0) delete o.x;
    sum += (o.x || 0) + p.x + Object.keys(p).length + f.a + (f.m19 || 0) + l.r.z.w + s.b + s.c[0] + o.later;
    if (i % 1000 === 0) keep.push([o, p, f, l, s, () => o.y + i]);
  }
  for (const [o, p, f, l, s, g] of keep) sum += Object.keys(o).join().length + Object.keys(f).length + l.q + s.c.length + g();
  return sum;
}
log(churn9(12000));
const seventy9 = {}; for (let i = 0; i < 70; i++) seventy9["b" + i] = i;
function lit9(i) { return { a: i, b: i, a: "again", get c() { return this.b; }, ["d" + i % 3]: 1, __proto__: { up: i }, e() { return super.up; } }; }
for (let i = 0; i < 5; i++) { const o = lit9(i); log(Object.keys(o), o.a, o.c, o.e(), Object.keys({ ...seventy9, z: 1 }).length); }
})();
// More names on prototypes than LOOK_CACHE starts with, all in use at once; and more keys than the shapes' table does.
(function () {
const wide9 = []; for (let i = 0; i < 40; i++) { const c = {}; for (let j = 0; j < 60; j++) c["f" + i + "_" + j] = j; wide9.push(Object.create(Object.create(c))); }
function readAll9(name) { const get = new Function("o", "return o." + name); return get; }
const getters9 = wide9.map((o, i) => Array.from({ length: 60 }, (_, j) => readAll9("f" + i + "_" + j)));
let reads = 0; for (let r = 0; r < 4; r++) for (let i = 0; i < 40; i++) for (let j = 0; j < 60; j++) reads += getters9[i][j](wide9[i]) + (getters9[i][j](wide9[(i + 1) % 40]) === undefined ? 1 : 1e6);
log(reads); Object.getPrototypeOf(Object.getPrototypeOf(wide9[3])).f3_7 = 1000; Object.getPrototypeOf(wide9[3]).f3_8 = 2000; log(getters9[3][7](wide9[3]), getters9[3][8](wide9[3]), getters9[3][9](wide9[3]));
})();
// A derived constructor's `this` is a variable that super() sets and the return reads.
(function () {
class Base9 { constructor(v) { this.x = v; } }
class Sup9 extends Base9 { constructor(c, r) { if (c > 0) super(c); if (c > 1) super(c); if (r) return r; } }
class Arrow9 extends Base9 { constructor(c) { const f = () => super(c); if (c) f(); } }
class Loop9 extends Base9 { constructor(n) { let t = 0; for (let i = 0; i < n; i++) t += i; super(t); for (let i = 0; i < n; i++) this.x += i; } }
class Try9 extends Base9 { constructor(c) { try { if (c) super(c); this.y = 1; } catch (e) { if (!c) super(5); } } }
for (const f of [() => new Sup9(0), () => new Sup9(1), () => new Sup9(2), () => new Sup9(1, { o: 1 }), () => new Sup9(1, 7), () => new Sup9(0, { o: 2 }), () => new Arrow9(0), () => new Arrow9(3), () => new Loop9(9), () => new Try9(0), () => new Try9(4)])
  for (let i = 0; i < 2; i++) try { log(JSON.stringify(f())); } catch (e) { log(e.name); }
})();
// A remembered lookup when the prototype changes under it in each way there is.
(function () {
function hi9(o) { return [o.hi, o.bye]; }
const pa9 = { hi: "a" }, pb9 = { hi: "b", bye: "B" }, ob9 = [Object.create(pa9), Object.create(pa9), { __proto__: pa9 }];
log(ob9.map(hi9)); Object.setPrototypeOf(ob9[0], pb9); Reflect.setPrototypeOf(ob9[1], pb9); ob9[2].__proto__ = pb9; log(ob9.map(hi9)); Object.setPrototypeOf(pb9, { deep: 1 }); pa9.bye = "late"; Object.setPrototypeOf(pb9, null); delete pb9.bye; log(ob9.map(hi9)); Object.setPrototypeOf(pb9, pa9); log(ob9.map(hi9));
})();
// The text of an error about a proxy whose traps throw while it is written.
(function () {
for (const bad of ["getOwnPropertyDescriptor", "ownKeys"]) {
  const px = new Proxy({ a: 1, b: 2 }, { deleteProperty() { return false; }, [bad]() { throw new RangeError("trap"); } });
  for (let i = 0; i < 3; i++) try { (function () { "use strict"; delete px.a; })(); } catch (e) { log(e.name); }
}
})();
console.log(out.join("\n"));
