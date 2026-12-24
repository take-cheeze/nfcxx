// Functions of one realm called by hot functions of another: whose errors, prototypes and `this` they use.
const before = (o, f) => { let r; for (let i = 0; i < 3; i++) r = f.call(o, i); return r; };
class Early { constructor(x) { this.x = x; } twice() { return this.x * 2; } }
const early = new Early(4);
let warm = 0;
for (let i = 0; i < 50; i++) warm += before(early, function (n) { return this.twice() + n; });
console.log(warm);
const there = $262.createRealm(), other = there.global;
there.evalScript(`
  function kind(v) { return v instanceof Array ? "mine" : Array.isArray(v) ? "theirs" : typeof v; }
  function list(n) { const r = []; for (let i = 0; i < n; i++) r.push({ i }); return r; }
  function boom(o) { return o.missing.deeper; }
  function sloppy() { return this; }
  function back(f, n) { let s = 0; for (let i = 0; i < n; i++) s += f(i); return s; }
  class Base { constructor() { this.made = "there"; } }
  class Bad extends Base { constructor(r) { if (r !== undefined) return r; } }
  var arrow = () => [1, 2, 3].map(x => x * 2);
`);
function hot(n) {
  const out = [];
  for (let i = 0; i < n; i++) {
    const l = other.list(2), a = other.arrow();
    out.push(other.kind(l), other.kind([i]), l instanceof Array, l instanceof other.Array, Object.getPrototypeOf(l[0]) === other.Object.prototype,
      a.join(), a instanceof other.Array, other.sloppy() === other, (0, other.sloppy)() === other, other.back(x => { if ([] instanceof Array) return x; }, 4));
  }
  return out.join(" ");
}
console.log(hot(3));
function errors(f, n) {
  const seen = [];
  for (let i = 0; i < n; i++) {
    try { seen.push(f(i)); } catch (e) { seen.push(e.name, e instanceof TypeError || e instanceof ReferenceError, e instanceof other.TypeError || e instanceof other.ReferenceError); }
    seen.push([] instanceof Array);
  }
  return seen.join(" ");
}
console.log(errors(() => other.boom({}), 2));
console.log(errors(() => { undefined.x; }, 2));
console.log(errors(() => new (other.eval("Bad"))(), 2));
console.log(errors(() => new (other.eval("Bad"))(5), 2));
console.log(errors(() => new other.Array(-1), 2));
console.log(errors(() => other.Array.prototype.concat.call([1], 2) instanceof Array, 2));
console.log(errors(() => other.Function.prototype.call.call(5), 2));
console.log(errors(() => other.Function.prototype.apply.call(Math.max, null, 5), 2));
class Mixed extends other.eval("Base") { constructor(go) { if (go) super(); } }
console.log(errors(() => new Mixed(1).made, 2), errors(() => new Mixed(0), 2));
other.Object.prototype.late = 1;
console.log(errors(() => [other.list(1)[0].late, {}.late].join("|"), 2));
delete other.Object.prototype.late;
console.log(errors(() => [other.list(1)[0].late, {}.late].join("|"), 2), before(early, function (n) { return this.twice() + n; }));
// The other realm's built-ins calling functions that were compiled before that realm was made.
function own(x) { const l = [x]; return l instanceof Array && ![].late; }
const theirs = other.eval("[1, 2, 3]");
console.log(errors(() => [theirs.map(own), theirs.filter(own).length, theirs.reduce((a, x) => a && own(x), true), theirs.map(own) instanceof other.Array].join(), 2));
