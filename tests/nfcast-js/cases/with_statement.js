// The with statement (sloppy code only): names are looked up in the object first.
const log = (...a) => console.log(a.map(String).join(' '));
var o = { a: 1, b: 2, f() { return this === o; }, hidden: 'h', [Symbol.unscopables]: { hidden: true } }, a = 'outer', hidden = 'outer hidden';
with (o) { log(a, b, f(), hidden, typeof a, typeof nope, delete b, 'b' in o); a = 10; var c = 5; b = 7; newGlobal = 1; }
log(o.a, a, c, o.b, typeof newGlobal);
function g(p) { with (p) { var inner = x + y; x++; return () => x + inner; } } log(g({ x: 1, y: 2 })());
with ({ x: 1 }) { with ({ y: 2 }) { let z = 3; log(x + y + z); } }
with ('str') { log(length, toUpperCase()); }
try { with (null) {} } catch (e) { log(e.name); }
function strictFn() { 'use strict'; return 1; } log(strictFn());
