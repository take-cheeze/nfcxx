// The length of a typed array through the look-up cache, stores that clamp, and strings kept in their cells.
var a = new Float32Array(5), r = [];
function L(x) { return x.length; }
for (var i = 0; i < 3; i++) r.push(L(a));
r.push(L([1, 2]), L('abc'), L(new Uint8Array(7)), L({ length: 9 }), L(function (x, y) {}), L({}));
Object.defineProperty(a, 'length', { value: 'own' }); r.push(L(a));
var b = new Float32Array(3); r.push(L(b));
Object.defineProperty(Float32Array.prototype, 'length', { get: function () { return 'mine'; }, configurable: true }); r.push(L(b), L(new Uint8Array(2)));
delete Float32Array.prototype.length; r.push(L(b));
class S extends Uint8Array { get length() { return super.length + 100; } } r.push(L(new S(4)));
var c = new Uint8Array(4); Object.setPrototypeOf(c, null); r.push(L(c));
var d = new Uint8Array(4); Object.setPrototypeOf(d, []); r.push(L(d));
var o = Object.create(new Uint8Array(3)); try { r.push(L(o)); } catch (e) { r.push(e.constructor.name); }
var buf = new ArrayBuffer(8, { maxByteLength: 16 }), t = new Uint8Array(buf); r.push(L(t)); buf.resize(12); r.push(L(t)); 
var cc = new Uint8ClampedArray(9); [300, -4, 0.5, 1.5, 2.5, NaN, 254.5, '7', 255.9].forEach(function (v, i) { cc[i] = v; }); r.push(Array.from(cc).join());
delete Object.getPrototypeOf(Uint8Array.prototype).length; r.push(L(new Uint8Array(4)));
console.log(JSON.stringify(r.map(String)));
var out = [];
[1e15, 9007199254740991, -5, 0, -0, 1023, 1024, 1e21, 123456789012345680000, 0.1].forEach(function (n) { out.push(String(n), 'a' + n, n + 'b'); });
console.log(out.join(' '));
// a text longer than a cell, one that fits exactly, halves joined late, and single characters
var long = 'x'.repeat(199) + 'é', halves = long + long.slice(1) + '\u4e2d', keys = {};
for (var i = 0; i < 300; i++) keys[String.fromCharCode(i)] = i;
console.log(halves.length, halves[199], halves.charAt(398), halves.at(-1), halves.indexOf('é', 200), Object.keys(keys).length, keys['a'], keys['é'[0]], keys['\u0100'], 'a\0b'.length, ('a\0b' + 1).length);
for (var n = 210; n < 240; n++) { var t = 'y'.repeat(n), u = t + 'z'; if (u.length !== n + 1 || u.slice(-2) !== 'yz' || u.slice(0, n) !== t) console.log('wrong at', n); }
