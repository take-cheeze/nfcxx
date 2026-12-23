// Direct eval: the code sees and changes the caller's variables (damage formulas in MV read a, b, v this way).
const log = (...a) => console.log(a.map(String).join(' '));
function damage(a, b, v) { const item = { formula: 'a.atk * 4 - b.def * 2 + v[1]' }; let sign = -1; return eval(item.formula) * sign; }
log(damage({ atk: 10 }, { def: 3 }, [0, 5]));
function f(x) { var y = 2; eval('x = x + y; var z = 9; y = z;'); return [x, y].join(); } log(f(1));
function g() { let c = 0; const inc = () => eval('++c'); inc(); inc(); return c; } log(g());
function h() { return eval('arguments.length + this.k'); } log(h.call({ k: 10 }, 1, 2));
var top = 1; eval('var fromEval = top + 1; function evalFn() { return fromEval; }'); log(fromEval, evalFn(), eval('1;2;3'), eval('if (true) { 7 }'));
function strictOne() { 'use strict'; var q = 1; eval('var q2 = 5; q = q2'); return q + typeof q2; } log(strictOne());
function k() { const c = 1; try { eval('c = 2'); } catch (e) { return e.name; } } log(k());
var indirect = eval; var gx = 'global'; function l() { var gx = 'local'; return indirect('gx') + '/' + eval('gx') + '/' + (0, eval)('gx'); } log(l());
class C { #p = 3; m() { return eval('this.#p * 2'); } } log(new C().m());
function nested() { var a = 1; return eval("eval('a + 1') + 1"); } log(nested());
function tdz() { try { eval('later'); } catch (e) { return e.name; } let later = 1; } log(tdz());
