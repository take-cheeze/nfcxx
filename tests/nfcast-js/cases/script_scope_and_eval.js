// Top-level let, const and class are the scripts' own scope; what eval returns, keeps and declares; destructuring order.
function show() { console.log(Array.prototype.map.call(arguments, String).join(' ')); }
let topLet = 1; const topConst = 2; class TopClass {} var topVar = 3; function topFn() { return topLet + topConst; }
show('topLet' in globalThis, 'topConst' in globalThis, 'TopClass' in globalThis, 'topVar' in globalThis, typeof topLet, typeof TopClass, topFn());
topLet = 5; show(topFn(), (function () { try { topConst = 1; } catch (e) { return e.constructor.name + ': ' + e.message; } })());
show((function () { try { return later; } catch (e) { return e.message; } })(), (function () { try { return typeof later; } catch (e) { return e.constructor.name; } })());
let later = 'now'; show(later, delete globalThis.topVar, (0, eval)('delete topVar'), (0, eval)('delete topLet'));
var d = Object.getOwnPropertyDescriptor(globalThis, 'topVar'); show(d.value, d.configurable, d.enumerable);
['let topLet', 'var topConst', 'let topVar', 'function TopClass() {}'].forEach(function (src) { try { (0, eval)(src); show('ok', src); } catch (e) { show(e.constructor.name, src); } });
globalThis.shadowed = 'property'; function readShadowed() { return shadowed; } show(readShadowed());
(0, eval)('let evalLet = 1; const evalConst = 2; var evalVar = 3; function evalFn() {} class EvalClass {}');
show(typeof evalLet, typeof evalConst, typeof evalVar, typeof evalFn, typeof EvalClass, delete globalThis.evalVar);
(0, eval)('"use strict"; var strictVar = 1; function strictFn() {}'); show(typeof strictVar, typeof strictFn);

// completion values
['1; if (false) 2;', '1; do { 2; break; } while (0)', '1; do { } while (0)', '3; for (var i = 0; i < 2; i++) i;', '4; try { 5 } finally { 6 }', '1; try { throw 1 } catch (e) { }', '7; var x = 8;', '1; switch (1) { case 1: }',
 '9; { }', '2; while (false);', '1; for (var k in {}) 3;'].forEach(function (src) { show(JSON.stringify(src), (0, eval)(src)); });

// the same source evaluated again and again at one place: compiled once, but each time in the caller's own scope
function damage(a, b, v, formula) { var value = eval(formula); return value; }
var out = []; for (var n = 0; n < 5; n++) out.push(damage({ atk: 10 + n }, { def: n }, [0, n * 100], n % 2 ? 'a.atk * 4 - b.def * 2' : 'a.atk + v[1]'));
show(out.join());
function counters() { return eval('var c = 0; (function () { return ++c; })'); } var c1 = counters(), c2 = counters(); show(c1(), c1(), c2());
function tags() { return eval('(function (s) { return s; })`x`'); } show(tags() === tags());

// an assignment's targets are evaluated before the iterator is stepped, which is closed when they throw
(function () {
  var log = [], it = { [Symbol.iterator]() { return { next() { log.push('next'); return { value: log.length, done: false }; }, return() { log.push('return'); return {}; } }; } };
  function o(n) { log.push('target ' + n); return {}; }
  [o(1).a, o(2)[log.push('key')]] = it; show(log.join());
  log = []; try { [(function () { throw new Error('x'); })().a] = it; } catch (e) { log.push(e.message); } show(log.join());
  var h = {}; [h.x, h['y'], ...h.rest] = [1, 2, 3, 4]; [h.d = 7] = []; show(JSON.stringify(h));
  function* g() { [{}[yield]] = it; } log = []; var gen = g(); gen.next(); gen.return(); show(log.join());
})();

// what must not run away: an endless iterator closed, sizes past what is held
(function () {
  var log = []; try { new Map({ [Symbol.iterator]() { return { next() { return { value: 1, done: false }; }, return() { log.push('closed'); return {}; } }; } }); } catch (e) { log.push(e.constructor.name); } show(log.join());
  class Seen extends Map { set(k, v) { log.push(k); return super.set(k, v); } } log = []; new Seen([['a', 1], ['b', 2]]); show(log.join());
  try { 'x'.repeat(2 ** 30); show('made'); } catch (e) { show(e.constructor.name); }
  try { Array.prototype.slice.call({ length: 2 ** 40 }); } catch (e) { show(e.constructor.name, e.message); }
})();

// species in slice and splice; the copying methods ignore it
(function () {
  class Mine extends Array {} var m = Mine.from([3, 1, 2]);
  show(m.slice(1) instanceof Mine, m.splice(0, 1) instanceof Mine, m.length, m.toSorted() instanceof Mine, m.toReversed().join(), m.toSpliced(0, 1).join());
  show(`${'it\'s {ok}'.replace(/['{]/g, '"')} ${/}/.test('}')} ${[1, 2].map(function (x) { return `<${x / 2}>`; }).join('/')}`);
})();

// case, normalization, regular expressions with every character's case
show('Straße ŉ ΑΣ ΑΣΑ İ ǅ'.toUpperCase(), 'ΑΣ ΑΣΑ Σ İI ǅ'.toLowerCase(), '𐐨'.toUpperCase() === '𐐀', '\u1E9B\u0323'.normalize('NFKD').length, '\u0041\u030A'.normalize() === '\u00C5', '\uAC01'.normalize('NFD').length, 'e\u0301'.normalize('NFC').length);
try { 'a'.normalize('x'); } catch (e) { show(e.constructor.name); }
show(/\u212a/i.test('k'), /\u212a/iu.test('k'), /\w/iu.test('\u017f'), /[^\W]/iu.test('\u212a'), /σ/i.test('ς'), /[а-я]/i.test('Ж'), /ß/i.test('ẞ'), /ß/iu.test('ẞ'), /(ǆ)\1/i.test('ǆǅ'));
show(/^[\w--[a-c]]+$/v.test('xyz'), /^[\w--[a-c]]$/v.test('a'), /^[\p{L}&&[a-zé]]+$/v.test('é'), /^[\q{abc|d}x]$/v.exec('abc')[0], /^\p{RGI_Emoji}$/v.test('👨‍👩‍👧'), /^\p{Emoji_Keycap_Sequence}$/v.test('1️⃣'), /[^\p{L}]/iv.test('A'), new RegExp('.', 'v').flags, new RegExp('.', 'v').unicodeSets);
['[a--b&&c]', '[a-z--b]', '[(]', '[&&]', '[^\\q{ab}]', '\\P{RGI_Emoji}'].forEach(function (p) { try { new RegExp(p, 'v'); show('ok', p); } catch (e) { show(e.constructor.name, p); } });
show(/(?<a\u0062>x)/.exec('x').groups.ab, /(?<π>x)/.exec('x').groups.π);
