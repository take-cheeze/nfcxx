// Proxy: the traps, their invariants, callable and revocable proxies, proxies in a prototype chain.
function log() { console.log(Array.prototype.slice.call(arguments).map(String).join(' ')); }
var seen = [];
var p = new Proxy({ a: 1 }, {
  get(t, k, r) { seen.push('get ' + String(k)); return Reflect.get(t, k, r); },
  has(t, k) { seen.push('has ' + k); return k in t; },
  set(t, k, v) { seen.push('set ' + k); t[k] = v; return true; },
  deleteProperty(t, k) { seen.push('del ' + k); return delete t[k]; },
  ownKeys(t) { seen.push('keys'); return Reflect.ownKeys(t); },
  getOwnPropertyDescriptor(t, k) { seen.push('desc ' + k); return Reflect.getOwnPropertyDescriptor(t, k); },
  defineProperty(t, k, d) { seen.push('define ' + k); return Reflect.defineProperty(t, k, d); }
});
log(p.a, 'a' in p, 'z' in p);
p.b = 2;
delete p.a;
Object.defineProperty(p, 'c', { value: 3, enumerable: true, configurable: true });
log(Object.keys(p), JSON.stringify(p), Object.prototype.hasOwnProperty.call(p, 'b'));
log(seen.join());

var f = new Proxy(function (x) { return x * 2; }, { apply(t, self, args) { return t(args[0]) + 1; }, construct(t, args) { return { made: args[0] }; } });
log(f(4), new f(7).made, typeof f, typeof p, Array.isArray(new Proxy([], {})), Object.prototype.toString.call(new Proxy([], {})));
var plain = new Proxy({ x: 1, y: { z: 2 } }, {});
plain.w = 3;
log(JSON.stringify(plain), plain instanceof Object, Object.getPrototypeOf(plain) === Object.prototype, Object.isFrozen(Object.freeze(new Proxy({ q: 1 }, {}))));
var heir = Object.create(new Proxy({}, { get(t, k) { return typeof k === 'string' ? 'from ' + k : undefined; }, set(t, k, v, r) { Object.defineProperty(r, k, { value: v + 1, writable: true, enumerable: true, configurable: true }); return true; } }));
heir.n = 1;
log(heir.anything, heir.n);
for (var k in new Proxy({ m: 1, n: 2 }, {})) log(k);
var r = Proxy.revocable({}, {});
r.revoke();
try { r.proxy.x; } catch (e) { log(e.name); }
try { new Proxy(Object.freeze({ a: 1 }), { get() { return 2; } }).a; } catch (e) { log(e.name); }
try { Object.keys(new Proxy({}, { ownKeys() { return ['a', 'a']; } })); } catch (e) { log(e.name); }
try { 'use strict'; (function () { 'use strict'; new Proxy({}, { set() { return false; } }).x = 1; })(); } catch (e) { log(e.name); }
class Base { constructor() { return new Proxy(this, { get(t, k) { return k in t ? t[k] : 'dflt'; } }); } }
class Derived extends Base { v = 5; }
var d = new Derived();
log(d.v, d.other);
log([...new Proxy([1, 2, 3], {})], Object.entries(new Proxy({ q: 1 }, {})).join(), new Proxy([1, 2, 3], {}).map(function (x) { return x + 1; }));
log(Reflect.ownKeys(new Proxy({ a: 1, [Symbol.iterator]: 2 }, {})).length, Object.assign({}, new Proxy({ a: 1 }, {})).a);
// an error's message looks at a proxy's target: no trap runs for it
(function () {
  'use strict';
  var log = [], p = new Proxy({ a: 1 }, { deleteProperty() { return false; }, ownKeys() { log.push('ownKeys'); throw 1; }, getOwnPropertyDescriptor() { log.push('gopd'); } });
  try { delete p.a; } catch (e) { console.log(e.constructor.name, log.length); }
  var r = Proxy.revocable({}, {}); r.revoke();
  console.log(new Proxy({ a: 1, b: [2] }, {}), new Proxy([1, 2], {}), r.proxy);
})();
