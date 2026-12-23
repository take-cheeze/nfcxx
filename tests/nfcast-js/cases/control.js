// Control flow: loops, labels, switch, exceptions and finally on every way out.
const log = (...xs) => console.log(xs.map(String).join(' '));
let out = [];
for (let i = 0; i < 5; i++) { if (i === 1) continue; if (i === 4) break; out.push(i); }
let n = 0; while (true) { if (++n > 3) break; } out.push(n);
do { n--; } while (n > 0); out.push(n);
for (;;) { break; }
for (var a = 0, b = 10; a < b; a += 3, b -= 3) out.push(a + ':' + b);
log(out.join());
out = [];
outer: for (let i = 0; i < 3; i++) { for (let j = 0; j < 3; j++) { if (j === 1) continue outer; if (i === 2) break outer; out.push(i + '' + j); } }
blk: { out.push('in'); if (out.length) break blk; out.push('never'); }
log(out.join());
out = [];
for (const k in { a: 1, b: 2 }) out.push(k);
for (const k in [7, 8]) out.push(typeof k + k);
for (const k in 'ab') out.push(k);
for (const k in null) out.push('never');
for (var kk in { x: 1 }) ; out.push(kk);
const del = { a: 1, b: 2, c: 3 }; for (const k in del) { out.push(k); delete del.b; }
log(out.join());
out = [];
for (const x of [1, 2, 3]) { if (x === 2) continue; out.push(x); }
for (const ch of 'hi') out.push(ch);
for (const [k, v] of Object.entries({ p: 1 })) out.push(k + v);
for (const x of new Set([1, 1, 2])) out.push('s' + x);
let ext; for (ext of [9, 8]) ; out.push(ext);
const grow = [1, 2]; for (const x of grow) { if (grow.length < 4) grow.push(x * 10); out.push(x); }
log(out.join());
function sw(x) {
  const r = [];
  switch (x) { case 1: r.push('one'); case 2: r.push('two'); break; case 'str': r.push('string'); break; default: r.push('default'); case 3: r.push('three'); }
  return r.join('+');
}
log(sw(1), sw(2), sw('str'), sw(3), sw(99), sw('1'));
function swLoop() { const r = []; for (let i = 0; i < 4; i++) { switch (i) { case 1: continue; case 2: break; default: r.push('d' + i); } r.push('after' + i); } return r.join(); }
log(swLoop());
function tc(kind) {
  const r = [];
  try {
    r.push('try');
    if (kind === 'throw') throw new Error('E');
    if (kind === 'return') return r.concat('returned').join();
    r.push('end');
  } catch (e) {
    r.push('catch ' + e.message);
    if (kind === 'throw') return r.concat('from catch').join();
  } finally {
    r.push('finally');
    log('finally runs for', kind, r.join());
  }
  return r.join();
}
log(tc('none')); log(tc('throw')); log(tc('return'));
function finallyOverrides() { try { return 'try'; } finally { return 'finally'; } }
function finallyOrder() { const r = []; try { try { throw 1; } finally { r.push('inner'); } } catch (e) { r.push('outer ' + e); } finally { r.push('last'); } return r.join(); }
function loopFinally() { const r = []; for (let i = 0; i < 3; i++) { try { if (i === 0) continue; if (i === 2) break; r.push('body' + i); } finally { r.push('f' + i); } } return r.join(); }
function nestedReturn() { const r = []; const f = () => { try { try { return 'v'; } finally { r.push('f1'); } } finally { r.push('f2'); } }; return f() + r.join(); }
function rethrow() { try { try { throw new TypeError('inner'); } catch (e) { throw new RangeError('from catch: ' + e.message); } } catch (e) { return e.name + ' ' + e.message; } }
function throwInFinally() { try { try { throw 'a'; } finally { throw 'b'; } } catch (e) { return e; } }
function labelFinally() { const r = []; out: for (const i of [1, 2]) { for (const j of [1, 2]) { try { if (j === 2) continue out; r.push(i + '' + j); } finally { r.push('f'); } } } return r.join(); }
log(finallyOverrides(), finallyOrder(), loopFinally(), nestedReturn(), rethrow(), throwInFinally(), labelFinally());
function deepThrow(n) { if (n === 0) throw new Error('bottom'); return deepThrow(n - 1); }
try { deepThrow(50); } catch (e) { log(e.message, e instanceof Error); }
try { throw { code: 42 }; } catch ({ code }) { log(code); }
try { throw 'str'; } catch (e) { log(typeof e, e); }
try { try { null.f(); } finally { log('cleanup'); } } catch (e) { log(e.constructor.name); }
const r2 = []; for (const x of [1, 2, 3]) { try { if (x === 2) throw x; r2.push(x); } catch (e) { r2.push('c' + e); continue; } finally { r2.push('f'); } r2.push('after'); } log(r2.join());
let t = 0; if (t) log('no'); else if (t === 0) log('zero'); else log('no');
log(t ? 'a' : t === 0 ? 'b' : 'c', (() => { if (true) return 'r1'; return 'r2'; })(), (() => { for (const x of [1]) return x; })());
var x = 0; a: b: for (;;) { x++; if (x < 3) continue a; break b; } log(x);
