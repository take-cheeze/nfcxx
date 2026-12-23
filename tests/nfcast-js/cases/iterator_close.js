// iterator close: see the file's own lines; the expected output is Node.js's (regen.sh).
function mk(log, n) { var i = 0; return { [Symbol.iterator]() { return this; }, next() { log.push('next'); return i < n ? { value: i++, done: false } : { done: true }; }, return() { log.push('return'); return {}; } }; }
var log = []; for (var x of mk(log, 5)) { if (x === 1) break; } console.log(log.join());
log = []; for (var x of mk(log, 2)) { } console.log(log.join());
log = []; try { for (var x of mk(log, 5)) { throw 1; } } catch (e) { console.log(log.join(), e); }
log = []; (function () { for (var x of mk(log, 5)) { return; } })(); console.log(log.join());
log = []; var [a, b] = mk(log, 5); console.log(log.join(), a, b);
log = []; var [a, b, c] = mk(log, 2); console.log(log.join(), a, b, c);
log = []; var [a, ...r] = mk(log, 3); console.log(log.join(), a, r.join());
log = []; try { var [a = (() => { throw 2; })()] = mk(log, 0); } catch (e) { console.log(log.join(), e); }
log = []; outer: for (var x of mk(log, 3)) { for (var y of mk(log, 3)) { continue outer; } } console.log(log.join());
function* g() { try { yield 1; yield 2; } finally { console.log('gen closed'); } } for (var v of g()) break; var [first] = g(); console.log(first);
function* inf() { var i = 0; for (;;) yield i++; } var [p, q, , s] = inf(); console.log(p, q, s);
var [m, n] = [n, m] = [1, 2]; console.log(m, n, [..."ab"].length);
