// PROTO_CACHE: a lookup through the prototype chain is remembered; everything that changes its answer must be seen
function wide(o) { for (var i = 0; i < 20; i++) o['w' + i] = i; return o; }
function get(o) { return o.m; }
function put(o, v) { o.m = v; return Object.prototype.hasOwnProperty.call(o, 'm'); }
function call(o) { return typeof o.f === 'function' ? o.f() : 'none'; }
[false, true].forEach(function (big) {
  var mk = big ? wide : function (o) { return o; }, out = [];
  var A = mk({}), B = mk(Object.create(A)), C = mk(Object.create(B)), o = mk(Object.create(C));
  out.push(get(o), get(o)); A.m = 1; out.push(get(o), get(o)); C.m = 3; out.push(get(o)); B.m = 2; out.push(get(o));
  delete C.m; out.push(get(o)); delete B.m; out.push(get(o)); A.m = 9; out.push(get(o)); delete A.m; out.push(get(o));
  Object.prototype.m = 'op'; out.push(get(o)); delete Object.prototype.m; out.push(get(o));
  Object.defineProperty(B, 'm', { get: function () { return 'g' + (this === o); }, set: function (v) { out.push('set' + v); }, configurable: true });
  out.push(get(o), put(o, 5)); Object.defineProperty(B, 'm', { value: 7, writable: false, configurable: true }); out.push(get(o), put(o, 5));
  Object.defineProperty(B, 'm', { value: 8, writable: true, configurable: true }); out.push(put(o, 6), get(o)); delete o.m;
  var D = { m: 'D' }; Object.setPrototypeOf(C, D); out.push(get(o)); Object.setPrototypeOf(C, null); out.push(get(o)); Reflect.setPrototypeOf(C, B); out.push(get(o));
  C.__proto__ = D; out.push(get(o)); C.__proto__ = B;
  Object.setPrototypeOf(B, new Proxy({}, { get: function (t, k) { return 'px' + String(k); } })); delete B.m; out.push(get(o)); Object.setPrototypeOf(B, A);
  var s = Symbol('s'); function sym(x) { return x[s]; } out.push(sym(o)); A[s] = 's'; out.push(sym(o)); delete A[s]; out.push(sym(o));
  // properties that go leave the others where they are to be found
  var h = mk({}); for (var i = 0; i < 30; i++) h['k' + i] = i; for (i = 0; i < 30; i += 3) delete h['k' + i]; h.k0 = 'again';
  out.push(Object.keys(h).filter(function (k) { return k[0] === 'k'; }).map(function (k) { return h[k]; }).join(''));
  console.log(out.map(String).join(' '));
});
// functions as prototypes, whose name and prototype are made when asked for; classes; arrays; typed arrays
class P { static s() { return 'P.s'; } f() { return 'P.f'; } } class Q extends P {} var q = new Q();
console.log(Q.s(), call(q), Q.name, Object.create(Q).name, Object.create(function zed() {}).name, Object.create([1, 2]).length, Object.create(new Uint8Array(2))[1]);
P.prototype.f = function () { return 'new'; }; console.log(call(q)); Q.prototype.f = function () { return 'nearer'; }; console.log(call(q)); q.f = function () { return 'own'; }; console.log(call(q)); delete q.f; delete Q.prototype.f; delete P.prototype.f; console.log(call(q));
// objects that are collected: their places are used again by others
for (var round = 0, bad = 0; round < 300; round++) {
  var base = { v: round }, mid = Object.create(base), leaf = Object.create(mid);
  if (leaf.v !== round || leaf.nothing !== undefined) bad++;
  if (round % 2) mid.v = -round; if (leaf.v !== (round % 2 ? -round : round)) bad++;
  for (var g = 0, junk; g < 40; g++) junk = { a: g, b: [g] };
}
console.log(bad);
// small index keys on plain objects, with one on the prototype
var dict = {}; for (var i = 0; i < 2000; i += 9) dict[i] = i; var hit = 0; for (i = 0; i < 2000; i++) if (dict[i] !== undefined) hit++;
Object.prototype[5] = 'five'; console.log(hit, dict[5], [][5], 'abc'[5], dict[9]); delete Object.prototype[5]; console.log(dict[5]);
// a constructor's assignments: a setter, or a read-only property, that comes later
function K() { this.z = 1; } var k1 = new K(); Object.defineProperty(K.prototype, 'z', { set: function (v) { this._z = v * 2; }, configurable: true }); var k2 = new K(); console.log(k1.z, k2.z, k2._z);
Object.defineProperty(K.prototype, 'z', { value: 4, writable: false }); console.log(new K().z);
let globalThing = 1; var viaGlobal = Object.create(globalThis); console.log(viaGlobal.later, viaGlobal.viaGlobal === viaGlobal); globalThis.later = 'l'; console.log(viaGlobal.later);
// a typed array in the chain ends the look-up of a name that is a number in another spelling
var ta = new Uint8Array(1), under = Object.create(ta), seen = 0; Object.defineProperty(Object.prototype, '1.5', { set: function () { seen++; }, get: function () { return 'far'; }, configurable: true });
({})['1.5'] = 1; under['1.5'] = 1; console.log(seen, ({})['1.5'], under['1.5'], Object.keys(under).length); delete Object.prototype['1.5'];
