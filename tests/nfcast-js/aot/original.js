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
// Two regular expression literals in one function: each keeps its own program.
function patterns(s) { let n = 0; for (let i = 0; i < 3; i++) { if (/^a+$/.test(s)) n += 1; if (/b/i.test(s)) n += 10; } return n; }
log(patterns("aa"), patterns("B"), patterns("ab"), patterns("c"));
console.log(out.join("\n"));
