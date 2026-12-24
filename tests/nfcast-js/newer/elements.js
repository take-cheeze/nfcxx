// Elements read and written on the short ways through the evaluator, and what must not take them.
const log = (...a) => console.log(...a);
function put(a, i, v) { a[i] = v; return a[i]; }
function call(a, i) { return a[i](); }
for (const C of [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array, BigInt64Array]) {
  const a = new C(3), big = C === BigInt64Array;
  for (const v of [1, 1.5, -1, 254.5, 70000, 4294967297, NaN, Infinity]) if (!big || Number.isInteger(v)) log(C.name, v, put(a, 1, big ? BigInt(v) : v));
  log(put(a, 3, big ? 1n : 1), put(a, -1, big ? 1n : 1), a.length);
}
if (ArrayBuffer.prototype.transferToImmutable) {
  for (const C of [Uint8Array, Int32Array, Float64Array]) {
    const a = new C(new ArrayBuffer(8).transferToImmutable());
    try { (function () { 'use strict'; a[0] = 7; })(); log('stored'); } catch (e) { log(e.name, a[0]); }
    log((function (a) { a[0] = 1; return a[0]; })(a));
  }
}
const f = Object.freeze([1, 2]);
try { (function () { 'use strict'; f[0] = 3; })(); } catch (e) { log(e.name, f[0]); }
log(call([function () { return this.length; }, 1], 0));
try { call([1], 0); } catch (e) { log(e.name); }
try { call([], 'x'); } catch (e) { log(e.name); }
log(call({ 0() { return this === undefined ? 'none' : 'object'; } }, 0));
// map defines its results: no setter up the chain is asked, and a hole stays one
Object.defineProperty(Array.prototype, 1, { configurable: true, get() { return 'proto'; }, set() { log('setter'); } });
log([1, , 3].map((x) => x + '!').join());
delete Array.prototype[1];
log(1 in [1, , 3].map((x) => x), [3, 4].map(function (x, i, a) { return this.k + x + i + a.length; }, { k: 10 }));
class D { constructor() { this.v = 5; } go() { return [1, 2].map((x) => x + this.v); } }
log(new D().go(), (function () { return [1].map((x) => new.target === undefined && arguments[0]); })('arg'));
function N() { this.r = [1].map(() => new.target === N); }
log(new N().r, [0, NaN, '', 'a', 1n, 0n, null, undefined, {}].map((v) => !v).join(), [5 % 7, 7 % 7, -5 % 7, 5.5 % 7, 5 % Infinity, 0 % 5, 5 % 0]);
let depth = 0;
const down = () => { depth++; down(); };
try { down(); } catch (e) { log(e.name, depth > 100); }
