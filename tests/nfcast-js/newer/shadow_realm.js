// ShadowRealm: code with a global object and built-ins of its own; only primitives and wrapped functions cross.
var r = new ShadowRealm();
console.log(r.evaluate('var x = 40; x + 2'), typeof x);
console.log(r.evaluate('globalThis.Array') === Array, r.evaluate('Symbol.iterator') === Symbol.iterator);
var add = r.evaluate('(function add(a, b) { return a + b; })');
console.log(add(1, 2), add.name, add.length, Object.getPrototypeOf(add) === Function.prototype);
console.log(r.evaluate('f => f(3) + 1')(x => x * 2));
for (var code of ['({})', 'throw new RangeError("no")', 'var 1;']) {
  try { r.evaluate(code); } catch (e) { console.log(e.constructor === TypeError || e.constructor === SyntaxError, e.name); }
}
try { add({}); } catch (e) { console.log(e instanceof TypeError); }
// an exception that passes through frames of both realms leaves each in its own
console.log(r.evaluate('f => { try { f(); } catch (e) { return e instanceof TypeError && [] instanceof Array; } }')(() => { throw 1; }), [] instanceof Array);
var gen = r.evaluate('var g = (function* () { yield [] instanceof Array; yield 2; })(); () => g.next().value');
console.log(gen(), [] instanceof Array, gen(), gen());
(function () { arguments.length = 4; console.log([...arguments].length, Math.max.apply(null, arguments)); })(1, 2, 3);
