// The fused instructions on operands that they leave to the general path.
var out = [];
function post(v) { var a = [10, 20, 30], i = v; var r = a[i++]; var s = i--; return [String(r), String(s), typeof s, String(i)].join(); }
out.push(post(0), post('1'), post(2n), post(null), post(undefined), post({ valueOf: function () { return 1; } }));
function tdz(k) { try { if (k == 0) { q++; } if (k == 1) { return q++; } if (k == 2) { return [q[0]]; } if (k == 3) { for (;; q++) if (q > 3) return q; } let q = 1; } catch (e) { return e.name; } }
out.push(tdz(0), tdz(1), tdz(2), tdz(3));
function first(x) { return x[0]; }
out.push(first([7]), first([]), first([, 1]), first('ab'), first(new Uint8Array([5])), first({ 0: 'k' }));
[null, undefined].forEach(function (x) { try { first(x); } catch (e) { out.push(e.message); } });
function loop(n, i) { var c = 0; for (; i < n; i++) { c++; if (c > 5) break; } return c + ':' + String(i); }
out.push(loop(3, 0), loop('3', 0), loop(3, '1'), loop(3n, 0n), loop(NaN, 0), loop(2.5, 0.25), loop({ valueOf: function () { return 2; } }, 0));
function same(x, y) { var r = ''; if (x === 1) r += 'one '; if (x === y) r += 'same '; if (x !== y) r += 'other '; if (!(x === 2)) r += 'not2 '; return r + (x === 1) + (x !== y) + (x === y ? 'T' : 'F'); }
out.push(same(1, 1), same('1', '1'), same(NaN, NaN), same(2, '2'), same(undefined, undefined), same(null, undefined), same(0, -0), same(1n, 1n));
class B { m() { return 'B.m'; } get g() { return function () { return this === undefined ? 'u' : this.constructor.name; }; } }
class C extends B { constructor(early) { if (early) { try { this.m(); } catch (e) { out.push(e.name); } } super(); out.push(this.m(), this.g()); this.m = function () { return 'own'; }; out.push(this.m()); } }
new C(true); new C(false);
(function () { try { this.nothing(); } catch (e) { out.push(e.message); } try { 'use strict'; (function () { 'use strict'; this.x(); })(); } catch (e) { out.push(e.message); } }).call(3);
function* g(n) { for (var i = 0; i < n; i++) { var k = i; yield k++ + k; } return 'end'; }
out.push([...g(4)].join(), Array.from(g(2)).length);
function rec(n) { if (n === 0) return 0; return n + rec(n - 1); }
out.push(rec(500), new (function () { return 5; })() instanceof Object, new (function () { return [5]; })()[0]);
var arrow = function () { return (() => this.v)(); }; out.push(arrow.call({ v: 'av' }));
for (var j = 0, big = 0; j < 100000; j++) { var o = { a: j, b: [j] }; if (o.a === 99999) big = o.b[0]; } out.push(big);
console.log(out.join('\n'));
