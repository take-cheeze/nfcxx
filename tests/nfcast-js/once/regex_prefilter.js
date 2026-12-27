// The searches that skip positions (docs/notes/nfcast-js.md, NEEDLE and HEADS): random patterns over random texts, short ones
// and ones long enough for HEADS, made mostly of the patterns' own pieces so that near misses are common. SEED and COUNT may be set
// by a line written in front, to run more of them against Node.js.
var seed = typeof SEED === 'number' ? SEED : 1, count = typeof COUNT === 'number' ? COUNT : 2000;
function rnd(n) { seed = (seed * 1103515245 + 12345) % 2147483648; return Math.floor(seed / 65536) % n; }
function pick(a) { return a[rnd(a.length)]; }
var words = ['foo', 'bar', 'fob', 'ab', 'b', 'xyz', '-', ' ', '1', 'é', 'Kk', '\u{1F600}', '\ud83d', '\u{1F600}a', 'ſs', '\n'];
var sets = ['\\w', '\\d', '\\s', '.', '[a-f]', '[^o]', '[^a-z]', '\\W', '[é-ü]', '[xyz-]', '\\D', '[^\\s]'];
function atom(d) {
  var k = rnd(d > 0 ? 16 : 9);
  if (k < 6) return pick(words);
  if (k < 9) return pick(sets);
  if (k < 11) return '(' + alt(d - 1) + ')';
  if (k < 13) return '(?:' + alt(d - 1) + ')';
  return pick(['(?=', '(?!', '(?<=', '(?<!', '\\b(?:', '(?:']) + alt(d - 1) + ')';
}
function seq(d) {
  var s = '';
  for (var n = 1 + rnd(4); n > 0; n--) {
    var a = atom(d), q = rnd(8);
    if (q < 3 && !/^\(\?<?[=!]/.test(a)) a = (a.length > 1 && !/^[\\[(]/.test(a) ? '(?:' + a + ')' : a) + pick(['*', '+', '?', '{2}', '{1,3}', '{0,2}', '+?', '*?', '??', '{0}', '{2,}']);
    s += a;
    if (rnd(14) === 0) s += pick(['^', '$', '\\b', '\\B']);
  }
  return s;
}
function alt(d) { var s = seq(d); while (rnd(3) === 0) s += '|' + (rnd(10) ? seq(d) : ''); return s; }
function text(n) { var s = ''; while (s.length < n) s += rnd(3) ? pick(words) : pick(['a', 'f', 'o', 'fo', '12', ' ', 'z', 'K', '\u212a', '\ude00', '_', 'ü', '\r\n']); return s; }
var flags = ['', 'g', 'i', 'm', 's', 'u', 'gu', 'giu', 'gi', 'gms', 'y', 'gy'], h = 0, matched = 0;
function add(x) { var s = JSON.stringify(x); for (var i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) | 0; }
// Cases for each rule of the filters, over short texts and after 300 characters that match nothing.
var fixed = [
  ['(?:ab)?foo', 'x?foo', '(?:a|xb){0,2}foo', '[ab]*foo', 'a+(?:b|c)*foo', '(a)\\1foo', '(?:ab)+foo', '(?:fo)*foob', 'f+o{0,3}ob', '(?=.*b)f?oo', '(?<=a)foo', '(?<!a)foo', '\\bfoo\\b', '^a?foo', 'foo$', '(?:a{2}|b)foo', '.foo', '..foo', '.{0,2}foo', '[^o]?foo'],
  ['foo', 'xfoo', 'ababfoo', 'aafoo', 'xbxbfoob', 'ffoofoob', 'acbfoo\nafoo', '\u{1F600}foo', '\u{1F600}\u{1F600}foo', 'é\u{1F600}foo', 'fo', 'oofo', 'AFOO', 'bafoo-foo'],
  ['foo|b', 'ab|c|x', 'fo|ba|z', 'foo|bar|baz|b1', '.b|é-', '[^x]b|c', '\\ude00c', '\\ude00?c', '\\u{1F600}|a1', '(?:a|b)(?:1|2)', 'a(?:|1)|b2', '(?:a1|b2)*c|x1', 'a|b|c1|d1|e1|f1|g1|h1|i1|j1', '(?!ab)a.|b1'],
  ['b', 'a1', 'fo', 'x1b', 'é-', '\u{1F600}b', '\u{1F600}c', '\ude00c', '\u{1F600}', 'j1', 'h1 i1', 'ac', 'a', 'xab', 'AB', 'é1b']];
var filler = new Array(76).join('q ;\n');
for (var g = 0; g < 4; g += 2) fixed[g].forEach(function (p) { ['', 'g', 'i', 'u', 'gu', 'giu', 'gs'].forEach(function (f) { fixed[g + 1].forEach(function (t) { [t, filler + t, filler + t + filler + t].forEach(function (t) {
  add([t.match(new RegExp(p, f)), t.search(new RegExp(p, f)), t.replace(new RegExp(p, f), '<$&>')]);
}); }); }); console.log(p, h); });
var texts = []; for (var i = 0; i < 40; i++) texts.push(text(i < 28 ? i : 300 + 10 * i));
for (var c = 1; c <= count; c++) {
  var p = alt(2), f = pick(flags), r = new RegExp(p, f);
  for (var j = 0; j < 8; j++) {
    var t = j < 5 ? texts[rnd(28)] : texts[28 + rnd(12)], m = t.match(r);
    if (m) matched++;
    add([m, m && m.index]);
    r.lastIndex = rnd(t.length + 1);
    m = r.exec(t);
    add([m, m && m.index, r.lastIndex]);
    add([t.search(r), t.replace(r, '<$&>'), t.split(r, 9)]);
  }
  if (typeof TRACE !== 'undefined') console.log(c, h, JSON.stringify(p), f);
  else if (c % 100 === 0) console.log(c, matched, h);
}
