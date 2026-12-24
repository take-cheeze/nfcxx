// for await closes its iterator; yield* passes on and reports what its delegate does; an array's length; names of values
// under computed keys.
function show() { console.log(Array.prototype.map.call(arguments, String).join(' ')); }
(function () {
  function* inner(log) { try { yield 1; yield 2; } finally { log.push('inner closed'); } }
  var log = [], g = (function* () { yield* inner(log); })(); g.next(); show(JSON.stringify(g.return('r')), log.join());
  var own = { value: 1, done: false, extra: 'kept' }, it = { [Symbol.iterator]() { return { next() { return own; }, return() { return 1; } }; } };
  var h = (function* () { try { yield* it; } catch (e) { yield e.constructor.name; } })(); show(h.next() === own, h.return().value);
  var bad = { [Symbol.iterator]() { return { next() { return { done: false, get value() { log.push('value read'); return 5; } }; } }; } };
  log = []; var k = (function* () { yield* bad; })(); k.next(); show(log.length); for (var v of (function* () { yield* bad; })()) { show(v); break; }
})();
(function () {
  var a = [1, 2, 3, 4]; Object.defineProperty(a, 1, { value: 'fixed', configurable: false });
  a.length = 0; show(a.length, a.join()); (function () { 'use strict'; try { a.length = 0; } catch (e) { show(e.constructor.name); } })();
  var b = [1, 2]; Object.defineProperty(b, 'length', { writable: false }); b[2] = 3; b[0] = 'set'; show(b.length, b.join()); try { b.push(1); } catch (e) { show(e.constructor.name); }
  var d = Object.getOwnPropertyDescriptor(b, 'length'); show(d.writable, d.value, Object.isFrozen(b)); try { Object.defineProperty(b, 2, { value: 1 }); } catch (e) { show(e.constructor.name); }
  try { [].length = -1; } catch (e) { show(e.constructor.name); } try { Object.defineProperty([], 'length', { value: 1.5 }); } catch (e) { show(e.constructor.name); }
})();
(function () {
  var s = Symbol('sym'), none = Symbol(), k = 'key', o = { [k]: function () {}, [s]: () => 1, [none]: class {}, ['x' + 1]: class { static name() {} }, [k + 2]: function own() {}, get [none]() { return 1; } };
  show(o.key.name, o[s].name, o.key2.name, '|' + Object.getOwnPropertyDescriptor(o, none).get.name + '|');
  class F { [k] = function () {}; [s] = class {}; } var f = new F(); show(f.key.name, f[s].name);
  class A { m() { super.x = 1; } } try { A.prototype.m.call(Object.freeze({})); } catch (e) { show(e.constructor.name); }
})();
(async function () {
  function iter(log) { return { n: 0, next() { return Promise.resolve({ value: ++this.n, done: false }); }, return() { log.push('return'); return Promise.resolve({}); }, [Symbol.asyncIterator]() { return this; } }; }
  var log = []; for await (var x of iter(log)) if (x === 2) break; log.push('after break ' + x);
  try { for await (var y of iter(log)) throw new Error('body ' + y); } catch (e) { log.push(e.message); }
  log.push(await (async function () { for await (var z of iter(log)) return 'returned ' + z; })());
  outer: for (var i of [1, 2]) for await (var w of iter(log)) continue outer; log.push('continued');
  try { for await (var q of { [Symbol.asyncIterator]() { return { next() { return Promise.resolve({ value: 1, done: false }); }, return() { return Promise.resolve(1); } }; } }) break; } catch (e) { log.push(e.constructor.name); }
  try { await Array.fromAsync(iter(log), async function () { throw new Error('mapping'); }); } catch (e) { log.push(e.message); }
  show(log.join(', '));
})();
