// What the interpreter's fast paths must not change, and built-ins added with them.
function show() { console.log(Array.prototype.map.call(arguments, function (x) { return typeof x === 'string' ? x : Object.is(x, -0) ? '-0' : String(x); }).join(' ')); }

// remainder, bitwise operators and comparisons on numbers that are not small integers
show(-0 % 1, 7 % 3, -7 % 3, 5.5 % 2, 0 % 5, 4294967295 % 7, 4294967296 % 7, 5 % 0, 5 % Infinity, -5 % 3, 2 ** 53 % 3);
show(1.9 | 0, -1.9 | 0, 2147483648 | 0, 4294967295 >> 0, -1 >>> 0, 1 << 31, 1 << 32, NaN & 5, Infinity ^ 1, 3.7 & 2.2, '6' & 3, -0 | 0);
var cmp = []; for (var a of [1, '1', 'b', NaN, null, undefined, 2n]) cmp.push((a < 2 ? 'lt' : 'ge') + (a >= 1 ? '+' : '-'));
show(cmp.join(' '));
function loops() { var n = 0, i; for (i = 0; i < '3'; i++) n++; for (i = 10; i > 8.5; i--) n++; var j = 0; while (j <= 2) { j++; n++; } do { n++; } while (n < 0); return n; }
show(loops());

// i++ / i-- as statements, on values that are not numbers and on captured variables
function incs() {
  var s = '5', b = 10n, o = { valueOf: function () { return 41; } }, u, c = 0;
  s++; b--; o++; u++;
  var f = function () { c++; c++; c--; return c; };
  f(); f();
  return [s, typeof s, b, o, u, c].join(',');
}
show(incs());

// strings built by appending: read back whole, in parts, as keys, and compared
(function () {
  var s = '', parts = [];
  for (var i = 0; i < 3000; i++) { s += 'item' + i + ';'; parts.push('item' + i + ';'); }
  var t = parts.join('');
  show(s.length, s === t, s.slice(40, 52), s.indexOf('item2999'), s.charCodeAt(s.length - 1), s.split(';').length, s.lastIndexOf('item0;'));
  var o = {}; o[s] = 1; show(t in o, Object.keys(o)[0].length, JSON.stringify(s).length, (s + s).length, [s, 'x'].join('|').length, s.toUpperCase().slice(0, 9));
  var left = 'x'.repeat(200), both = left + left; show(both.length, both === 'x'.repeat(400), both < left + 'y', (both + 1).slice(-3));
})();

// properties: found on the object, up the chain, behind a getter, added and deleted between reads
(function () {
  function P() { this.own = 1; } P.prototype.up = 2; Object.defineProperty(P.prototype, 'viaGetter', { get: function () { return this.own + 40; } });
  var p = new P(), out = [];
  for (var i = 0; i < 3; i++) { out.push(p.own, p.up, p.viaGetter, p.missing); if (i === 0) p.up = 20; if (i === 1) delete p.up; }
  show(out.join(','));
  var big = {}; for (i = 0; i < 20; i++) big['k' + i] = i; big.k7 = 'seven'; show(big.k7, big.k19, big.nope);
  function f() {} show(typeof f.call, f.length, f.name, typeof f.prototype, f.hasOwnProperty('call'));
  var arr = [1, , 3]; show(0 in arr, 1 in arr, 2 in arr, 3 in arr, '0' in arr, 'length' in arr, arr.length, 'abc'.length);
})();
globalVar = 1; var seen = []; for (var gi = 0; gi < 3; gi++) { seen.push(globalVar); if (gi === 0) delete globalThis.globalVar, globalThis.other = 0, globalThis.globalVar = 'again'; else globalVar = gi; }
show(seen.join(','));

// regular expressions: a literal in a loop is a new object each time; the search skips positions without changing results
(function () {
  var idx = []; for (var i = 0; i < 3; i++) { var re = /a/g; re.test('aaa'); idx.push(re.lastIndex); }
  show(idx.join(','), /a/ === /a/);
  show('xxabcabc'.search(/abc/), /^abc/.test('zabc'), /^abc/m.test('z\nabc'), /(?:)/.exec('abc').index, /b*/.exec('abc')[0] === '', /[^a]/.exec('aab').index, /\bfoo/i.exec('a FOO').index);
  show('a1b22c333'.replace(/\d+/g, '#'), 'a1b22c333'.replace(/\d+/g, function (m, at) { return '<' + m.length + '@' + at + '>'; }), 'abc'.replace(/(b)/, '[$1$&$`$\']'), 'aaa'.replace(/a*?/g, '-'));
  show(JSON.stringify('a1b22'.match(/\d+/g)), 'abc'.match(/x/g), 'x-y_z'.split(/[-_]/).join('|'), '\u{1F600}a'.match(/./gu).length, 'ab'.match(/(?<first>a)/).groups.first);
  var custom = /a/g; custom.exec = function () { return null; }; show('aaa'.replace(custom, 'b'), 'aaa'.match(custom));
  var sticky = /a/y; sticky.lastIndex = 1; show(sticky.test('ba'), sticky.lastIndex, sticky.test('ba'), sticky.lastIndex);
})();

// built-ins
show(String.raw`a\n${1 + 1}b`, String.raw({ raw: ['x', 'y', 'z'] }, 1, 2, 3), String.raw.length);
show(JSON.stringify(Object.getOwnPropertyDescriptors({ a: 1 })), Object.keys(Object.getOwnPropertyDescriptors({ get b() { return 2; } }).b).join());
show([...Map.groupBy([1, 2, 3, 4, 5], function (x) { return x % 2 ? 'odd' : 'even'; })].join(' | '));
show(Math.acosh(1), Math.asinh(-0), Math.atanh(1), Math.asinh(1).toFixed(6), Math.acosh(0.5), Math.atanh(0.5).toFixed(6));
show((123456).toExponential(2), (0).toExponential(), (25).toExponential(0), (-1.5e-7).toExponential(), (1.45).toExponential(1), (255).toExponential(), NaN.toExponential(3), (1e21).toExponential(4));
(function () {
  var ta = new Int32Array(4), u8 = new Uint8Array(2), big = new BigInt64Array(1);
  show(Atomics.add(ta, 0, 5), Atomics.sub(ta, 0, 2), Atomics.load(ta, 0), Atomics.compareExchange(ta, 0, 3, 9), ta[0], Atomics.exchange(ta, 1, 7), Atomics.store(ta, 2, 3.7), ta.join());
  show(Atomics.add(u8, 0, 300), u8[0], Atomics.or(u8, 1, 0x105), u8[1], Atomics.xor(u8, 1, 1), Atomics.and(u8, 1, 6), u8[1], Atomics.add(big, 0, 5n), big[0]);
  show(Atomics.isLockFree(4), Atomics.isLockFree(3), Object.prototype.toString.call(Atomics), Atomics.add.name, Atomics.add.length, Atomics.notify(ta, 0, 1));
  try { Atomics.add(new Float64Array(1), 0, 1); } catch (e) { show(e.constructor.name); }
  try { Atomics.load(ta, 4); } catch (e) { show(e.constructor.name); }
})();

// names and lengths
(function () {
  var k = 'kk', y = Symbol('d'), o = { get a() { return 1; }, set a(v) {}, [k]() {}, [y]() {}, get [k + 1]() { return 1; } };
  var d = Object.getOwnPropertyDescriptor(o, 'a');
  show(d.get.name, '|', d.set.name, '|', o[k].name, '|', o[y].name, '|', Object.getOwnPropertyDescriptor(o, 'kk1').get.name);
  class C { get size() { return 0; } static get [y]() { return 0; } }
  show(Object.getOwnPropertyDescriptor(C.prototype, 'size').get.name, '|', Object.getOwnPropertyDescriptor(C, y).get.name, '|', Object.getOwnPropertyDescriptor(Map.prototype, 'size').get.name, '|', Object.getOwnPropertyDescriptor(RegExp.prototype, 'flags').get.name);
  show([].every.length, [].forEach.length, [].map.length, [].reduce.length, [].flat.length, [].copyWithin.length, [].toSpliced.length, [].findLast.length, new Map().forEach.length, new Uint8Array(1).fill.length, ''.anchor.name, [].with.name, RegExp.prototype[Symbol.replace].name, WeakMap.length);
  show([1, 2, 3].every(function (x) { return x > 0; }), [3, 4].map(function (x) { return this.k * x; }, { k: 2 }).join(), [1, 2, 3].reduce(function (p, x) { return p + x; }), [[1], [2]].flat().join());
})();

// the kinds of function
(function () {
  var GF = Object.getPrototypeOf(function* () {}), AF = Object.getPrototypeOf(async function () {}), AGF = Object.getPrototypeOf(async function* () {});
  show(GF.constructor.name, AF.constructor.name, AGF.constructor.name, Object.getPrototypeOf(GF) === Function.prototype, Object.prototype.toString.call(GF), GF.prototype.constructor === GF);
  var g = new GF.constructor('a', 'yield a; yield a * 2');
  show([...g(3)].join(), g instanceof Function, Object.getPrototypeOf(g) === GF, typeof globalThis.GeneratorFunction);
  function sloppy() { return [arguments.callee === sloppy, typeof arguments[Symbol.iterator], [...arguments].join(''), Object.getOwnPropertyNames(arguments).join()]; }
  show(sloppy(1, 2).join(' '));
  function strict() { 'use strict'; try { return arguments.callee; } catch (e) { return e.constructor.name; } }
  var T = Object.getOwnPropertyDescriptor(Function.prototype, 'caller').get;
  show(strict(), Object.isFrozen(T), T.name === '', T.length, T === Object.getOwnPropertyDescriptor(Function.prototype, 'arguments').set);
})();
