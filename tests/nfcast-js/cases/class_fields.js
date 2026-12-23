// class fields: see the file's own lines; the expected output is Node.js's (regen.sh).
class A {
  x = 1; #y = 2; static s = 'S'; static #ps = 'PS'; ['c' + 1] = this.x + 10; z;
  #m() { return 'm' + this.#y; } get #g() { return this.#y * 2; } set #g(v) { this.#y = v; }
  static #sm() { return A.#ps; } static sm() { return A.#sm() + this.s; }
  static { A.blk = 'B' + this.s; }
  run() { this.#g = 5; this.#y++; this.#y += 1; return [this.x, this.#y, this.#m(), this.#g, this.c1, 'z' in this, #y in this, #y in {}].join(); }
  static has(o) { return #m in o; }
  arrow = () => this.#y;
}
class B extends A { w = this.x + 100; #y = 'by'; constructor() { super(); this.v = this.w; } gety() { return this.#y; } }
const a = new A(), b = new B();
console.log(a.run(), A.sm(), A.blk, A.has(a), A.has({}), a.arrow(), b.v, b.gety(), b.run(), Object.keys(b).join(), JSON.stringify(a));
try { A.prototype.run.call({}); } catch (e) { console.log(e.name); }
class C { static x = C.name; static y = this.x + '!'; f = () => new.target; }
console.log(C.x, C.y, typeof new C().f(), tag`a${1}b${2}c`, ((s, ...v) => s.raw.join('|') + v.join())`x\n${1}y`);
function tag(s, ...v) { return s.join('-') + v.join('+') + Object.isFrozen(s) + s.raw.length; }
var o = { m() { return super.toString === Object.prototype.toString; }, ['k' + 1]: 1 }; console.log(o.m());
var \u0061bc = 5; console.log(abc, Reflect.ownKeys({a:1,[Symbol.iterator]:2}).length, Symbol.for('q') === Symbol.for('q'), encodeURIComponent('a b&日'), decodeURIComponent('%E6%97%A5'));
