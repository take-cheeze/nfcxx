// Annex B block functions, parameter dead zones, references under `with`, function source text, JSON reviver and
// replacer, Set methods, legacy accessors, yield* in async generators.
function log() { console.log(Array.prototype.slice.call(arguments).join(' ')); }

log(typeof hoisted); { function hoisted() { return 1; } } log(typeof hoisted, hoisted());
(function () {
  log(typeof inner);
  if (true) { function inner() {} }
  log(typeof inner);
  let shadow = 1;
  { function shadow() {} }
  log(typeof shadow);
  switch (1) { case 1: function inCase() { return 'c'; } }
  log(inCase());
})();
log(typeof hoisted);

function early(a = b, b) { return a; }
try { early(); } catch (e) { log(e.name); }
function self(x = x) {}
try { self(); } catch (e) { log(e.name); }
function later(a, b = a, c = () => b) { var b; return [a, b, c()].join(); }
log(later(1), later(1, 2), later.length);

var p = { y: 1 };
with (p) { y += 2; y++; ++y; var z = y--; y ||= 9; y &&= 7; var fresh = 3; }
log(p.y, z, fresh);

var named = function me() { me = 1; return typeof me; };
log(named());
log((function () { 'use strict'; var f = function me() { me = 1; }; try { f(); } catch (e) { return e.name; } })());

log((function f(a, b) { return a + b; }).toString());
log((class A { m() {} }).toString(), ((a) => a * 2).toString());
log(Object.getOwnPropertyDescriptor({ get x() { return 1; } }, 'x').get.toString(), Math.max.toString());
log(new Function('a', 'b', 'return a').toString().split('\n').join('|'));

log(JSON.parse('{"a":1,"b":[1,2,{"c":3}]}', function (k, v) { return typeof v === 'number' ? v + 1 : v; }).b[2].c);
log(JSON.stringify(JSON.parse('{"a":1,"b":2}', function (k, v) { return k === 'a' ? undefined : v; })));
log(JSON.stringify({ a: 1, b: [1, { a: 2, c: 3 }], c: 'x' }, ['a', 'b']));
log(JSON.stringify({ a: 1, b: new Date(0), c: [undefined, function () {}] }, function (k, v) { return typeof v === 'number' ? v * 2 : v; }, 1));
try { var cyc = {}; cyc.self = cyc; JSON.stringify(cyc, function (k, v) { return v; }); } catch (e) { log(e.name); }

var s = new Set([1, 2, 3]);
log([...s.union(new Set([3, 4]))], [...s.intersection(new Set([3, 4]))], [...s.difference(new Set([1]))], [...s.symmetricDifference(new Set([3, 4]))]);
log(s.isSubsetOf(new Set([1, 2, 3, 4])), s.isSupersetOf(new Set([1])), s.isDisjointFrom(new Set([9])));

var legacy = {};
legacy.__defineGetter__('g', function () { return 7; });
log(legacy.g, typeof legacy.__lookupGetter__('g'), legacy.__lookupSetter__('g'));
log('ab\uD800'.isWellFormed(), 'ab\uD800'.toWellFormed().charCodeAt(2), 'abc'.trimLeft === String.prototype.trimStart);

var n = 0;
out: for (var i = 0; i < 3; i++) { try { n++; continue; } finally { if (i === 1) break out; } }
log(n);

var seen = [];
var inner = { [Symbol.asyncIterator]() { return this; }, next(v) { seen.push('next ' + v); return { done: seen.length > 3, value: seen.length }; }, return(v) { seen.push('return ' + v); return { done: true, value: 'r' }; } };
async function* outer() { var r = yield* inner; seen.push('result ' + r); }
var it = outer();
it.next('a').then(function () { return it.next('b'); }).then(function () { return it.return('c'); }).then(function (r) { log(seen.join(), r.value, r.done); });
