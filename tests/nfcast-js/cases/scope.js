// Bindings: var hoisting, let / const blocks, the temporal dead zone, closures over loop variables, globals.
const log = (...xs) => console.log(xs.map(String).join(' '));
var g1 = 1; let g2 = 2; const g3 = 3;
log(globalThis.g1, typeof g2, g3, this === globalThis, typeof globalThis);
log(v1, typeof f1); var v1 = 1; function f1() {}
{ let a = 1; { let a = 2; log(a); } log(a); }
function tdz() { try { return x; } catch (e) { return e.name + ': ' + e.message; } let x = 1; }
log(tdz());
function tdzAssign() { try { y = 1; } catch (e) { return e.message; } let y; }
log(tdzAssign());
try { const k = 1; k = 2; } catch (e) { log(e.name + ': ' + e.message); }
try { undefinedName; } catch (e) { log(e.name + ': ' + e.message); }
try { undefinedFn(); } catch (e) { log(e.name + ': ' + e.message); }
implicit = 5; log(implicit, globalThis.implicit, delete globalThis.implicit, typeof implicit);
var fs = [];
for (var i = 0; i < 3; i++) fs.push(() => i);
log(fs.map(f => f()).join());
fs = [];
for (let j = 0; j < 3; j++) fs.push(() => j);
log(fs.map(f => f()).join());
fs = [];
for (let j = 0; j < 3; j++) { fs.push(() => j); j++; }
log(fs.map(f => f()).join());
fs = [];
for (const x of [1, 2, 3]) fs.push(() => x * 10);
for (const k in { a: 1, b: 2 }) fs.push(() => k);
log(fs.map(f => f()).join());
fs = [];
let w = 0;
while (w < 3) { let captured = w * w; fs.push(() => captured); w++; }
log(fs.map(f => f()).join());
function shadow(a) { var a; var b = a; { let a = 'inner'; b += a; } return b; }
log(shadow('outer'));
function varInBlock() { if (true) { var x = 1; } for (var k = 0; k < 2; k++) {} return x + k; }
log(varInBlock());
function fnHoist() { return typeof inner + typeof later; function inner() {} var later = 1; }
log(fnHoist());
function mutual(n) { return n === 0 ? 'even' : other(n - 1); function other(m) { return m === 0 ? 'odd' : mutual(m - 1); } }
log(mutual(10), mutual(7));
let outer = 'o';
function reads() { return outer; }
function writes() { outer = 'changed'; }
writes(); log(reads());
const mk = () => { let priv = 0; return [() => priv++, () => priv]; };
const [bump, peek] = mk(); bump(); bump(); log(peek());
function sw(x) { switch (x) { case 1: let a = 'one'; return a; default: let b = 'other'; return b; } }
log(sw(1), sw(2));
try { throw new Error('caught'); } catch (err) { var leaked = err.message; let hidden = 1; }
log(leaked, typeof err, typeof hidden);
try { throw 1; } catch { log('no binding'); }
label: { log('in'); break label; }
var dup = 1; var dup = 2; log(dup);
log(typeof undeclared, typeof undeclared === 'undefined', (() => { try { return typeof tdzVar; } catch (e) { return e.name; } let tdzVar; })());
log((function () { var undefined = 5; return undefined; })(), undefined, NaN, Infinity);
const frozen = Object.freeze({ a: 1 }); frozen.a = 2; frozen.b = 3; log(frozen.a, frozen.b, Object.isFrozen(frozen));
