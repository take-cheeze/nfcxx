// Classes: constructors, inheritance, super, static members, accessors, built-in subclasses.
const log = (...xs) => console.log(xs.map(String).join(' '));
class Point {
  constructor(x, y) { this.x = x; this.y = y; }
  get length() { return Math.hypot(this.x, this.y); }
  set scale(k) { this.x *= k; this.y *= k; }
  add(o) { return new Point(this.x + o.x, this.y + o.y); }
  toString() { return `(${this.x}, ${this.y})`; }
  static origin() { return new Point(0, 0); }
  static get dims() { return 2; }
  ['computed' + 1]() { return 'c1'; }
}
const p = new Point(3, 4);
p.scale = 2;
log(p, p.length, p.add(Point.origin()), Point.dims, p.computed1(), typeof Point, Point.name, Point.length, p.constructor === Point);
log(Object.keys(p).join(), Object.getOwnPropertyNames(Point.prototype).join(), Object.keys(Point.prototype).length, p instanceof Point, Point.prototype.isPrototypeOf(p));
try { Point(); } catch (e) { log(e.name + ': ' + e.message); }
class Point3 extends Point {
  constructor(x, y, z) { super(x, y); this.z = z; }
  get length() { return Math.hypot(super.length, this.z); }
  toString() { return super.toString().slice(0, -1) + `, ${this.z})`; }
  static origin() { const o = super.origin(); return new Point3(o.x, o.y, 0); }
}
const q = new Point3(1, 2, 2);
log(q, q.length, q instanceof Point, q instanceof Point3, Point3.origin(), Point3.dims, Object.getPrototypeOf(Point3) === Point, q.add(q) instanceof Point3);
class Base { constructor() { this.log = ['base']; this.init(); } init() { this.log.push('base init'); } who() { return 'base'; } }
class Mid extends Base { init() { super.init(); this.log.push('mid init'); } who() { return 'mid>' + super.who(); } }
class Leaf extends Mid { constructor(...args) { super(...args); this.log.push('leaf ctor'); } who() { return 'leaf>' + super.who(); } }
const leaf = new Leaf();
log(leaf.log.join('|'), leaf.who(), Leaf.name, new Mid().log.length);
class NoSuper extends Base { constructor() { try { this.x = 1; } catch (e) { NoSuper.err = e.name; } super(); } }
new NoSuper(); log(NoSuper.err);
class Forgot extends Base { constructor() { } }
try { new Forgot(); } catch (e) { log(e.name); }
class Twice extends Base { constructor() { super(); super(); } }
try { new Twice(); } catch (e) { log(e.name + ': ' + e.message); }
class Returns { constructor() { return { replaced: true }; } }
log(new Returns().replaced, new Returns() instanceof Returns);
class MyError extends Error {
  constructor(msg, code) { super(msg); this.name = 'MyError'; this.code = code; }
  describe() { return `${this.name}(${this.code}): ${this.message}`; }
}
try { throw new MyError('boom', 7); } catch (e) { log(e instanceof MyError, e instanceof Error, e.describe(), String(e), typeof e.stack); }
class Stack extends Array { peek() { return this[this.length - 1]; } }
const st = new Stack(); st.push(1, 2, 3);
log(st.peek(), st.length, st instanceof Array, Array.isArray(st), st.join('-'), st.map(x => x * 2).join());
class Registry extends Map { getOr(k, d) { return this.has(k) ? this.get(k) : d; } }
const reg = new Registry([['a', 1]]);
log(reg.getOr('a', 0), reg.getOr('b', 'dflt'), reg.size, reg instanceof Map);
const Anon = class { hi() { return 'anon'; } };
const Named = class Inner { name() { return 'named'; } };
log(new Anon().hi(), Anon.name, new Named().name(), Named.name);
function mixin(B) { return class extends B { mixed() { return 'mixed ' + this.who(); } }; }
log(new (mixin(Mid))().mixed());
class Shape { area() { return 0; } describe() { return `${this.constructor.name} with area ${this.area()}`; } }
class Sq extends Shape { constructor(s) { super(); this.s = s; } area() { return this.s ** 2; } }
log([new Shape(), new Sq(3)].map(s => s.describe()).join('; '));
function OldStyle() { this.v = 'old'; }
OldStyle.prototype.get = function () { return this.v; };
class FromOld extends OldStyle { get() { return super.get() + '+new'; } }
log(new FromOld().get(), new FromOld() instanceof OldStyle);
const objWithSuper = { __proto__: { hi() { return 'proto hi'; } }, hi() { return super.hi() + '!'; } };
log(objWithSuper.hi());
class Getters { constructor() { this._v = 1; } get v() { return this._v; } set v(x) { this._v = x * 10; } static set s(x) { Getters._s = x; } static get s() { return Getters._s; } }
const gg = new Getters(); gg.v = 5; Getters.s = 'S'; gg.v++;
log(gg.v, Getters.s, Object.getOwnPropertyDescriptor(Getters.prototype, 'v').set !== undefined);
log(typeof class {}, (class A {}).name, new (class { constructor(a = 5) { this.a = a; } })().a);
