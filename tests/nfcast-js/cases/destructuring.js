// Destructuring in declarations, parameters and assignments; spread.
const log = (...xs) => console.log(xs.map(x => typeof x === 'object' && x !== null ? JSON.stringify(x) : String(x)).join(' '));
const [a, b = 2, , c = 4, ...rest] = [1, undefined, 'skip', null, 5, 6];
log(a, b, c, rest);
const { x, y: why, z = 'dz', nested: { deep, list: [first, ...others] }, ...remaining } = { x: 1, y: 2, nested: { deep: 'D', list: [10, 20, 30] }, p: 'P', q: 'Q' };
log(x, why, z, deep, first, others, remaining);
let m, n, o;
[m, n] = [1, 2]; [m, n] = [n, m];
({ o, m: n = 'dn' } = { o: 'O' });
log(m, n, o);
const tgt = { arr: [] };
[tgt.first, tgt['second'], tgt.arr[2]] = 'xyz';
({ a: tgt.fromObj, ['comp' + 1]: tgt.comp } = { a: 'A', comp1: 'C' });
log(tgt);
function params({ id, opts: { flag = true, size } = {} }, [h, ...t] = [], ...more) { return [id, flag, size, h, t.length, more.length].join(); }
log(params({ id: 1 }), params({ id: 2, opts: { flag: false, size: 9 } }, 'abc', 1, 2), params.length);
const arrow = ([p, q], { r = p + q } = {}) => p * q + r;
log(arrow([2, 3]), arrow([2, 3], { r: 100 }));
for (const [k, { v }] of [['one', { v: 1 }], ['two', { v: 2 }]]) log(k, v);
for (const { length } of ['ab', 'cde']) log(length);
const [s1, s2, ...sRest] = 'hello'; log(s1, s2, sRest);
const [fromSet] = new Set(['S']); const [[mk, mv]] = new Map([['K', 'V']]); log(fromSet, mk, mv);
const { length, 0: zeroth, [1]: oneth } = ['a', 'b']; log(length, zeroth, oneth);
let count = 0; const dflt = () => ++count;
const [d1 = dflt(), d2 = dflt()] = [undefined, 'given']; const { e1 = dflt() } = { e1: null }; log(d1, d2, e1, count);
try { const { boom } = null; } catch (e) { log(e.name); }
try { const [nope] = undefined; } catch (e) { log(e.name); }
try { const [it] = 5; } catch (e) { log(e.name + ': ' + e.message); }
const merged = { ...{ a: 1, b: 2 }, b: 3, ...{ c: 4 } }, list = [0, ...[1, 2], ...'ab', ...new Set([3])];
log(merged, list, [...list].length, Math.min(...list.filter(Number.isFinite)));
const copy = [...list]; copy.push('x'); const { ...clone } = merged; clone.a = 99; log(list.length, merged.a);
function swap([l, r]) { return [r, l]; } log(swap([1, 2]));
const fnDefault = ({ a = 1, b = 2 } = {}, [c2 = 3] = []) => a + b + c2; log(fnDefault(), fnDefault({ a: 10 }, [20]));
var { v1, v2 } = { v1: 'var1', v2: 'var2' }; log(v1, v2);
let chain; const res = ([chain] = [7]); log(chain, res);
const holes = [, 1, , 2]; const [h0, h1, h2 = 'dh'] = holes; log(h0, h1, h2, holes.length, 0 in holes, 1 in holes);
const { a: { b: { c: deepest = 'dd' } = {} } = {} } = {}; log(deepest);
