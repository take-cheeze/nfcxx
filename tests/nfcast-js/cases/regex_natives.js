// a RegExp somebody changed goes the long way, with the same results
var calls = 0; class Counted extends RegExp { exec(s) { calls++; return super.exec(s); } }
var c = new Counted('(a)(b)?', 'g'); console.log('abaab'.replace(c, '<$1$2>'), 'abaab'.match(c).length, 'xabx'.split(new Counted('ab')).join(), c.test('zab'), calls);
var own = /a/g; own.exec = function () { calls = 'own'; return null; }; console.log('aaa'.replace(own, 'b'), own.test('a'), calls);
var frozen = Object.freeze(/a/g); try { 'aa'.replace(frozen, 'b'); } catch (e) { console.log(e.constructor.name); }
for (var m of 'a1b22'.matchAll(/([a-z])(\d+)/g)) console.log(m.index, m[1], m[2]);
try { 'x'.repeat(1 << 20).replace(/x+/g, '$&'.repeat(1 << 12)); } catch (e) { console.log(e.constructor.name); }
// single-character loops: greedy, lazy, bounded, giving characters back, over pairs
console.log(/a+ab/.exec('xaaab')[0], /a+?b/.exec('aab')[0], /^\w{2,3}\d/.exec('ab12')[0], /".*"/.exec('a "b" "c" d')[0], /".*?"/.exec('a "b" "c" d')[0], /[^,]*,x/.exec('a,b,x')[0], /(a*)*b/.exec('b')[1], /.+😀/u.exec('a😀😀b')[0].length);
var re = /./gu; re.lastIndex = 1; console.log(re.exec('😀a')[0].length, re.lastIndex, '<a href="x">t</a>'.replace(/<[^>]*>/g, ''), 'a, b ,c'.split(/\s*,\s*/).join('|'), '2026-12-24'.replace(/(\d+)-(\d+)-(\d+)/, '$3/$2/$1$$$4'));
function lit() { return /x/g; } console.log(lit() === lit(), lit().lastIndex, 'x1x2'.replace(lit(), function (m, at) { return at; }));
