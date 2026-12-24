// Built-ins newer than the Node.js the other outputs come from; this output was checked by hand against the proposals.
function show() { print(Array.prototype.join.call(arguments, ' ')); }
var hello = Uint8Array.fromBase64('SGVsbG8gd29ybGQ=');
show(hello.length, String.fromCharCode.apply(null, hello), hello.toBase64(), hello.toHex());
show(Uint8Array.fromHex('deadBEEF').join(), Uint8Array.fromHex('fbff').toBase64(), Uint8Array.fromHex('fbff').toBase64({ alphabet: 'base64url', omitPadding: true }));
show(Uint8Array.fromBase64('-_8', { alphabet: 'base64url' }).toHex(), Uint8Array.fromBase64(' Q U\nI= ').join(), Uint8Array.fromBase64('QUI', { lastChunkHandling: 'stop-before-partial' }).length);
var into = new Uint8Array(4), r = into.setFromBase64('QUJDREVGRw==');
show(JSON.stringify(r), into.join(), JSON.stringify(new Uint8Array(3).setFromHex('0a0b0c0d')), new Uint8Array(0).toBase64() === '');
[function () { Uint8Array.fromBase64('QQ=', { lastChunkHandling: 'strict' }); }, function () { Uint8Array.fromBase64('Q$JD'); }, function () { Uint8Array.fromBase64('QUI=', { lastChunkHandling: 'strict' }); },
 function () { Uint8Array.fromHex('abc'); }, function () { Uint8Array.fromHex('zz'); }, function () { Uint8Array.fromBase64(1); }, function () { new Uint8Array(1).toBase64({ alphabet: 'other' }); },
 function () { Uint8Array.prototype.toHex.call(new Int8Array(1)); }].forEach(function (f) { try { f(); show('no error'); } catch (e) { show(e.constructor.name); } });
var partial = new Uint8Array(4); try { partial.setFromBase64('QUJD!!!!'); } catch (e) { show(e.constructor.name, partial.join()); }

var e = new RangeError('boom'), d = Object.getOwnPropertyDescriptor(Error.prototype, 'stack');
show(Object.prototype.hasOwnProperty.call(e, 'stack'), typeof e.stack, e.stack.split('\n')[0], typeof d.get, typeof d.set, d.enumerable, d.configurable, d.get.name, '|', d.set.name);
show(d.get.call({}), d.get.call(Object.create(Error.prototype)), typeof d.get.call(e));
e.stack = 'mine'; show(e.stack, Object.keys(e).join(), typeof d.get.call(e));
var plain = {}; d.set.call(plain, 'given'); show(plain.stack);
[function () { d.get.call(1); }, function () { d.set.call(e, 5); }, function () { d.set.call(Error.prototype, 'x'); }, function () { d.set.call(Object.freeze({}), 'x'); }].forEach(function (f) { try { f(); show('no error'); } catch (x) { show(x.constructor.name); } });
show('abc'.search(1n), Atomics.pause(), Atomics.pause.length);
show(Math.sumPrecise([1, 2, 3]), Math.sumPrecise([1e20, 0.1, -1e20]), Math.sumPrecise([0.1, 0.2, 0.3]), Object.is(Math.sumPrecise([]), -0), Math.sumPrecise([1e308, 1e308, -1e308]), Math.sumPrecise([Infinity, 1]), Math.sumPrecise([NaN, 1]), Math.sumPrecise([1e308, 1e308]), Math.sumPrecise([Infinity, -Infinity]));
try { Math.sumPrecise([1, '2']); } catch (x) { show(x.constructor.name); }
var raw = JSON.rawJSON('1e1000');
show(JSON.stringify({ a: raw, b: [JSON.rawJSON('"x"')] }), JSON.isRawJSON(raw), JSON.isRawJSON({ rawJSON: '1' }), Object.isFrozen(raw), Object.getPrototypeOf(raw), raw.rawJSON, JSON.stringify(raw, function (k, v) { return v; }));
['{}', ' 1', '', 'nope'].forEach(function (t) { try { JSON.rawJSON(t); show('no error'); } catch (x) { show(x.constructor.name); } });
show(/(?i:a)b/.test('Ab'), /(?i:a)b/.test('AB'), /a(?-i:b)/i.test('AB'), /a(?-i:b)/i.test('Ab'), /^a(?m:^b)/.test('a\nb'), /a(?m:^b)/.test('a\nb'), /(?s:.)./.test('\n\n'), /(?i-s:A.)/.test('a\n'), /(?i:[a-c])/.test('B'));
['(?ii:a)', '(?i-i:a)', '(?-:a)', '(?x:a)'].forEach(function (p) { try { new RegExp(p); show('accepted'); } catch (x) { show(x.constructor.name); } });
var conversions = 0, onceKey = { toString: function () { conversions++; return 'p'; } }, holder = { p: 1 };
holder[onceKey] += 1; holder[onceKey]++; show(holder.p, conversions);
var dup = /(?:(?<y>\d{4})-(?<m>\d\d)|(?<m>\d\d)\/(?<y>\d{4}))/; show(JSON.stringify(dup.exec('12/2026').groups), JSON.stringify(dup.exec('2026-12').groups), /(?:(?<x>a)|(?<x>b))\k<x>/.test('bb'), '2026-12'.replace(dup, '$<m>.$<y>'));
try { new RegExp('(?<x>a)(?<x>b)'); show('ok'); } catch (x) { show(x.constructor.name); }

// A later script's let hides a global that functions have read and written already (the last one added, and one before it).
globalThis.hidden1 = 1; globalThis.hidden2 = 1;
function readHidden() { return [hidden1, hidden2].join(); }
function writeHidden(v) { hidden1 = v; hidden2 = v; }
readHidden(); writeHidden(1); readHidden();
$262.evalScript("let hidden1 = 2, hidden2 = 2;");
console.log(readHidden()); writeHidden(3); console.log(readHidden(), globalThis.hidden1, globalThis.hidden2);

// An argument's conversion may shorten the array it is about to be used on.
(function () {
  function cut(a, v) { return { valueOf() { a.length = 1; return v; } }; }
  let a = [1, 2, 3, 4, 5, 6, 7, 8];
  a.fill(9, 0, cut(a, 8));
  print(a.join());
  a = [1, 2, 3, 4, 5, 6, 7, 8];
  print(a.splice(cut(a, 2), 4).length, a.length);
  a = [1, 2, 3, 4];
  print(a.lastIndexOf(4, cut(a, 3)), a.at(cut(a, 3)));
})();
// What super.x is looked up on is found before the key and the value are evaluated.
(function () {
  const p = { get x() { return 'old'; }, set y(v) { print('set', v); } }, o = { __proto__: p, f() {
    super['y'] = (Object.setPrototypeOf(o, null), 1);
    Object.setPrototypeOf(o, p);
    print(super[{ toString() { Object.setPrototypeOf(o, { x: 'new' }); return 'x'; } }], super.x);
  }, g() { super.n = 1; super.n++; super['n'] += 2; return [super.n, this.n, super.m ??= 5, this.m]; } };
  o.f();
  print(String(o.g()));
})();
// Atomics.waitAsync: woken by a notify, in order.
(function () {
  const a = new Int32Array(new SharedArrayBuffer(8));
  print(Atomics.waitAsync(a, 0, 1).value, Atomics.waitAsync(a, 0, 0, 0).value);
  const w = [0, 0, 1].map((i) => Atomics.waitAsync(a, i, 0).value.then((v) => print('woken', i, v)));
  print(Atomics.notify(a, 0, 1), Atomics.notify(a, 0), Atomics.notify(a, 0), Atomics.notify(a, 1));
})();
try { new Function('new a?.b()'); } catch (e) { print(e.name); }
