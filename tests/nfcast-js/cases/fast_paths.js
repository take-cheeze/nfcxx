// The evaluator's short cuts (number operands, a property's remembered position, fused instruction pairs) against the
// programs that break what each one assumes: the general path must give the same answers.
function show(...a) { console.log(a.map(x => Object.is(x, -0) ? "-0" : typeof x === "string" ? JSON.stringify(x) : String(x)).join(" ")); }

// ---- integer and bit operators: numbers, and everything that is not one ----
(function() {
  var vals = [0, -0, 1, -1, 5, 7.9, -7.9, 2147483647, 2147483648, -2147483648, -2147483649, 4294967295, 4294967296, 1e21, -1e21,
              NaN, Infinity, -Infinity, 0.5, "12", "x", "", null, undefined, true, false, { valueOf() { return 42; } }, [3], []];
  for (var i = 0; i < vals.length; i++) {
    var v = vals[i];
    show(i, v | 0, v & 255, v ^ 1, v << 3, v >> 1, v >>> 1, v >>> 0, ~v, v << 33, v >> 32, v >>> 31);
    show(i, v + 1, v - 1, v < 3, v === 0, v === 5, v == 0, v != 1, v % 4, v % -4, 9 % v);
  }
  for (var a of [0, -0, 5, -5, 5.5, 2147483648, 4294967301, NaN, Infinity])
    for (var b of [0, -0, 3, -3, 2.5, 2147483647, 2147483648, NaN, Infinity]) show(a, b, a % b, a | b, a & b, a ^ b, a << b, a >> b, a >>> b, a == b, a === b, a !== b);
  show(1n | 2n, 5n & 3n, 5n ^ 1n, 1n << 3n, -8n >> 1n, 7n % 3n, 2n == 2, 2n === 2n, 3n < 4);
  try { show(1n | 0); } catch (e) { show(e.constructor.name); }
  try { show(1n + 1); } catch (e) { show(e.constructor.name); }
  var o = { valueOf() { calls++; return 6; } }, calls = 0;
  show(o | 0, o << 1, o - 1, o + 1, o < 7, o % 4, calls);
  var s = "3";
  show(s + 1, s - 1, s | 0, s < 10, s === 3, s == 3);
})();

// ---- locals: the dead zone through fused reads and writes ----
(function() {
  function two(k) {
    try {
      if (k === 0) return a + b;
      let a = 1;
      if (k === 1) return a + b;
      let b = 2;
      if (k === 2) { a = b; return a + b; }
      return a * b;
    } catch (e) { return e.constructor.name + ": " + e.message; }
  }
  show(two(0), two(1), two(2), two(3));
  function store(k) {
    try {
      if (k) x = 1;
      let x = 5;
      x = x + 1;
      return x;
    } catch (e) { return e.message; }
  }
  show(store(0), store(1));
  function prop(k) {
    try {
      if (k) return o.v;
      let o = { v: 7, f() { return this.v * 2; } };
      return o.v + o.f();
    } catch (e) { return e.message; }
  }
  show(prop(0), prop(1));
  // an assignment whose statement's end is also a jump's target
  var c = 0, x = 0, y = 0;
  for (var i = 0; i < 4; i++) { i & 1 && (x = i); i & 2 || (y = i); c += x + y; }
  show(c, x, y);
  var t = 0;
  for (var j = 0; j < 6; j++) t = (j % 3 ? t : j) | 0, t += (j > 2 ? j : -j) << 1;
  show(t);
})();

// ---- this: before super(), a primitive, an object ----
(function() {
  class A { constructor() { this.v = 1; } get twice() { return this.v * 2; } }
  class B extends A {
    constructor(early) {
      if (early) { try { this.v; } catch (e) { show(e.constructor.name); } }
      super();
      show(this.v, this.twice, this.nothing);
    }
  }
  new B(false); new B(true);
  function strictThis() { "use strict"; return this.length; }
  function sloppyThis() { return this.length; }
  show(strictThis.call("abc"), sloppyThis.call("abcd"), strictThis.call([1, 2]), strictThis.call({ length: 9 }));
  try { strictThis.call(undefined); } catch (e) { show(e.constructor.name); }
  Number.prototype.len2 = function() { "use strict"; return typeof this + this.toFixed(1); };
  show((5).len2());
  delete Number.prototype.len2;
})();

// ---- a property's remembered position, and what moves it ----
(function() {
  function get(o) { return o.x; }
  function set(o, v) { o.x = v; return o.x; }
  function call(o) { return o.m(); }
  var a = { x: 1, y: 2 }, b = { y: 2, x: 3 }, c = { w: 0, y: 2, x: 5 };
  show(get(a), get(b), get(c), get(a), get({}), get(Object.create(a)), get("str"), get(7), get([1]), get(function() {}));
  delete a.x; show(get(a)); a.z = 9; a.x = 4; show(get(a), set(a, 6), a.z);
  var d = { x: 1 };
  show(get(d));
  Object.defineProperty(d, "x", { get() { return "getter"; }, set(v) { this._x = v; }, configurable: true });
  show(get(d), set(d, 3), d._x);
  Object.defineProperty(d, "x", { value: 10, writable: false, configurable: true });
  show(get(d), set(d, 11));
  (function() { "use strict"; try { set(d, 12); d.x = 13; } catch (e) { show(e.constructor.name); } })();
  var f = Object.freeze({ x: 1 });
  show(set(f, 2), get(f));
  var p = new Proxy({ x: 1 }, { get(t, k) { return k === "x" ? "trapped" : t[k]; }, set(t, k, v) { t[k] = v * 2; return true; } });
  show(get(p), set(p, 4));
  var proto = { x: "inherited", m() { return "proto m " + this.x; } }, child = Object.create(proto);
  show(get(child), call(child));
  child.x = "own"; child.m = function() { return "own m"; };
  show(get(child), call(child));
  delete child.x; delete child.m;
  show(get(child), call(child));
  proto.m = function() { return "new proto m"; };
  show(call(child));
  Object.defineProperty(proto, "x", { get() { return "proto getter"; } });
  show(get(child), set(child, 1), Object.keys(child).length);
  // the same instruction over objects of many shapes
  var shapes = [], sum = 0;
  for (var i = 0; i < 12; i++) { var o = {}; for (var k = 0; k < i; k++) o["p" + k] = k; o.x = i; shapes.push(o); }
  for (var r = 0; r < 3; r++) for (var q of shapes) sum += get(q) + set(q, q.x + 1);
  show(sum);
  // length: an array's, a string's, an object's own
  function len(o) { return o.length; }
  function setLen(o, n) { o.length = n; return o.length; }
  var arr = [1, 2, 3], obj = { length: 5 };
  show(len(arr), len("four"), len(obj), len(new String("ab")), len(function(a, b) {}), setLen(obj, 7), setLen(arr, 1), arr.join(), setLen(obj, 8));
  // functions: name, length and prototype are made on first use
  function fn(a, b, c) {}
  function nm(o) { return o.name; }
  show(nm(fn), nm({ name: "o" }), nm(fn), get(fn), set(fn, 3), fn.x);
})();

// ---- globals: found again after they move, become accessors or go ----
var g1 = 1, g2 = 2;
function readG() { return typeof g3 === "undefined" ? g1 + g2 : g1 + g2 + g3; }
function writeG(v) { g1 = v; return g1; }
show(readG(), writeG(5), readG());
globalThis.g3 = 10; show(readG());
delete globalThis.g3; show(readG());
globalThis.g0 = 0; delete globalThis.g0;
var count = 0;
Object.defineProperty(globalThis, "g4", { get() { return ++count; }, set(v) { count = v; }, configurable: true });
function readG4() { return g4; }
function writeG4(v) { g4 = v; return count; }
show(readG4(), readG4(), writeG4(40), readG4());
Object.defineProperty(globalThis, "g4", { value: 7, writable: false, configurable: true });
show(readG4(), writeG4(8), readG4());
(function() { "use strict"; try { g4 = 9; } catch (e) { show(e.constructor.name); } try { missingGlobal = 1; } catch (e) { show(e.constructor.name); } })();
delete globalThis.g4;
try { readG4(); } catch (e) { show(e.constructor.name); }
globalThis.g4 = "back"; show(readG4());

// ---- typed arrays: the stores that are not a number into range ----
(function() {
  var u8 = new Uint8Array(4), c8 = new Uint8ClampedArray(4), i16 = new Int16Array(2), f32 = new Float32Array(2), f64 = new Float64Array(2), i32 = new Int32Array(2);
  u8[0] = 257; u8[1] = -1; u8[2] = 1.9; u8[3] = NaN; u8[4] = 9;
  c8[0] = 300; c8[1] = -5; c8[2] = 1.5; c8[3] = 2.5;
  i16[0] = 40000; i16[1] = "12"; f32[0] = 1.1; f32[1] = Infinity; f64[0] = -0; f64[1] = 1e300; i32[0] = 4294967297; i32[1] = { valueOf() { return 77; } };
  show(u8.join(), u8[4], c8.join(), i16.join(), f32.join(), Object.is(f64[0], -0), f64[1], i32.join());
  var big = new BigInt64Array(1);
  big[0] = 5n;
  try { big[0] = 5; } catch (e) { show(e.constructor.name, big[0]); }
  var order = [];
  u8[{ valueOf() { order.push("key"); return 0; }, toString() { order.push("key"); return "0"; } }] = { valueOf() { order.push("value"); return 3; } };
  show(order.join(), u8[0]);
  var rab = new ArrayBuffer(8, { maxByteLength: 16 }), view = new Uint8Array(rab);
  view[7] = 1; rab.resize(4); view[7] = 2; show(view.length, view[7]); rab.resize(8); show(view[7]);
  var arr = [1, 2, 3];
  arr[1] = 9; arr[5] = 1; Object.freeze(arr); arr[0] = 7; show(arr.join(), arr.length);
})();

// ---- typed arrays: a key that is a number's text without being an index is an element they have not, not a property ----
(function() {
  var u8 = new Uint8Array(4); u8[-1] = 9; u8[1.5] = 9; u8["-0"] = 3; u8["1e3"]=4; u8.foo = 5;
  show(u8[-1], u8[1.5], u8["-0"], u8["1e3"], u8.foo, Object.keys(u8).join(), -1 in u8, "1.5" in u8, 1.5 in u8);
  var f = new Float64Array(2); f["Infinity"] = 1; f.NaN = 2; f["-Infinity"] = 3; f["1.0"] = 4; f["+1"] = 5; f["4294967295"] = 6; f["1e21"]=7; f["1e+21"]=8; f["0.1"]=9; f["01"]=10;
  show(f.Infinity, f.NaN, f["-Infinity"], f["1.0"], f["+1"], f["4294967295"], f["1e21"], f["1e+21"], f["0.1"], f["01"], Object.keys(f).join());
  show(delete f["1.5"], delete f[5], delete f[0], Reflect.has(f, "NaN"), "1.0" in f, (() => { try { Object.defineProperty(f, "1.5", {value: 1}); return "defined"; } catch (e) { return e.constructor.name; } })(), Reflect.getOwnPropertyDescriptor(f, "-0"));
  var order = []; f[1.5] = { valueOf() { order.push("v"); return 1; } }; show(order.join());
  Object.prototype["2.5"] = "proto"; show(f[2.5], ({})[2.5], f.foo); delete Object.prototype["2.5"];
  var o = Object.create(f); show(o[1.5], o[9], o[0]);
})();
