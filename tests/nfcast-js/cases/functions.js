// Functions: closures, parameters, this, call / apply / bind, arrows.
const log = (...xs) => console.log(xs.map(String).join(' '));
function add(a, b) { return a + b; }
log(add(1, 2), add(1), add.length, add.name, typeof add, (function () {}).name === '', (() => {}).length);
function counter() { let n = 0; return { inc: () => ++n, dec: () => --n, get: function () { return n; } }; }
const c1 = counter(), c2 = counter();
c1.inc(); c1.inc(); c2.dec();
log(c1.get(), c2.get());
function defaults(a, b = a * 2, c = b + 1, ...rest) { return [a, b, c, rest.length, arguments.length].join(); }
log(defaults(1), defaults(1, 5), defaults(1, undefined, 3), defaults(1, null, 3, 4, 5), defaults.length);
function args() { return Array.prototype.slice.call(arguments, 1).join('|') + '/' + arguments.length + '/' + arguments[0]; }
log(args(1, 2, 3), args(), typeof arguments0());
function arguments0() { return arguments; }
const spread = (...xs) => xs.reduce((s, x) => s + x, 0);
log(spread(1, 2, 3), spread(...[4, 5], 6, ...'78'.split('').map(Number)), Math.max(...[1, 9, 3]), add(...[10, 20, 30]));
const obj = { v: 42, plain() { return this.v; }, arrow: () => typeof this, nested() { return [1].map(() => this.v)[0]; } };
log(obj.plain(), obj.arrow(), obj.nested(), obj['plain'](), (0, obj.plain) === obj.plain);
function who() { return this === undefined ? 'undef' : this === globalThis ? 'global' : this.id; }
log(who(), who.call({ id: 'A' }), who.apply({ id: 'B' }, []), who.bind({ id: 'C' })(), who.call(null));
function strict() { 'use strict'; return this === undefined; }
log(strict(), strict.call(5), who.call(7) === undefined);
function sum3(a, b, c) { return a + b + c; }
const part = sum3.bind(null, 1, 2);
log(part(3), part.name, part.length, sum3.apply(null, [1, 2, 3]), sum3.call(null, 4, 5, 6), sum3.apply(null, { length: 3, 0: 'x', 1: 'y', 2: 'z' }));
function Ctor(x) { this.x = x; }
Ctor.prototype.get = function () { return this.x; };
const BoundCtor = Ctor.bind(null, 9);
const made = new BoundCtor();
log(made.x, made instanceof Ctor, made.get(), new Ctor(1).constructor === Ctor, Ctor.prototype.constructor === Ctor);
function ret() { return { custom: true }; }
log(new ret().custom, new Ctor(2) instanceof Object, typeof new Function('a', 'b', 'return a * b'), new Function('a', 'b', 'return a * b')(6, 7));
const fact = function f(n) { return n <= 1 ? 1 : n * f(n - 1); };
log(fact(10), typeof f0(), (function () { return typeof inner; function inner() {} })());
function f0() { return hoisted; var hoisted = 1; }
log(hoistedFn(), typeof notYet);
function hoistedFn() { return 'hoisted'; }
var notYet = function () {};
const compose = (...fs) => x => fs.reduceRight((v, f) => f(v), x);
log(compose(x => x + 1, x => x * 2)(5), (a => b => c => a + b + c)(1)(2)(3), (() => ({ k: 1 }))().k, ((a, b = 2) => a + b)(1));
function deep(n) { return n === 0 ? 0 : 1 + deep(n - 1); }
log(deep(1500));
try { (function inf() { inf(); })(); } catch (e) { log(e instanceof RangeError, e.name); }
log((function () { return arguments.length; })(...[1, 2], 3), (function (a) { a = 9; return arguments[0]; })(1) !== undefined);
const o2 = { f() { return () => () => this === o2; } };
log(o2.f()()(), [1, 2, 3].map((x, i, arr) => arr.length - i).join(), [10, 20].map(parseIntish).join());
function parseIntish(x) { return x / 10; }
log(eval('1 + 2'), eval('var evald = 5; evald * 2'), evald, typeof eval, eval(7));
var getter = { get v() { return add(1, 2); }, set v(x) { this._v = x * 2; } };
getter.v = 5;
log(getter.v, getter._v, (function () { return typeof this; }).call('s'), toStringish(add));
function toStringish(f) { return f.toString().indexOf('function') === 0; }
