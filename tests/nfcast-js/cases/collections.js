// Map, Set, Symbol.iterator and the iteration protocol.
const log = (...xs) => console.log(xs.map(x => typeof x === 'object' && x !== null ? JSON.stringify(x) : String(x)).join(' '));
const m = new Map([['a', 1], ['b', 2]]);
m.set('c', 3).set('a', 10);
const objKey = {}, fnKey = () => 1;
m.set(objKey, 'obj').set(fnKey, 'fn').set(NaN, 'nan').set(0, 'zero').set('0', 'str0').set(null, 'null').set(undefined, 'undef');
log(m.size, m.get('a'), m.get(objKey), m.get({}), m.get(fnKey), m.get(NaN), m.get(-0), m.get('0'), m.get(null), m.get(undefined), m.get('zz'), m.has('b'), m.has('zz'));
log(m.delete('b'), m.delete('b'), m.size, [...m.keys()].map(k => typeof k === 'function' ? 'fn' : String(k)).join(), [...m.values()].join(), [...m.entries()].length, [...m][0], m instanceof Map, typeof m);
const order = []; m.forEach((v, k, map) => order.push(String(k) + '=' + v + (map === m))); log(order.slice(0, 2));
const mm = new Map(); mm.set(1, 'a'); mm.set(2, 'b'); mm.set(3, 'c');
const during = []; for (const [k, v] of mm) { during.push(k + v); if (k === 1) { mm.delete(2); mm.set(4, 'd'); } } log(during, mm.size);
mm.clear(); log(mm.size, [...mm], mm.get(1));
const s = new Set([3, 1, 3, 2, 1]);
s.add(4).add(1); s.delete(3);
log(s.size, [...s], s.has(1), s.has(3), [...s.values()], [...s.keys()], [...s.entries()][0], [...new Set('hello')].join(''), new Set().size);
const uniq = xs => [...new Set(xs)]; log(uniq([1, '1', 1, NaN, NaN, 0, -0]).map(String));
const sv = []; s.forEach((v, v2, set) => sv.push(v === v2 && set === s)); log(sv);
const range = { from: 1, to: 4, [Symbol.iterator]() { let cur = this.from, last = this.to; return { next: () => cur <= last ? { value: cur++, done: false } : { value: undefined, done: true } }; } };
log([...range], Array.from(range), Math.max(...range), new Set(range).size, new Map([...range].map(x => [x, x * x])).get(3));
let sum = 0; for (const x of range) { if (x === 3) break; sum += x; } log(sum);
const [r1, r2, ...rr] = range; log(r1, r2, rr);
class Tree { constructor(v, kids = []) { this.v = v; this.kids = kids; } [Symbol.iterator]() { const flat = [this.v]; for (const k of this.kids) flat.push(...k); return flat[Symbol.iterator](); } }
log([...new Tree(1, [new Tree(2, [new Tree(3)]), new Tree(4)])]);
const itr = [1, 2][Symbol.iterator](); log(itr.next(), itr.next(), itr.next(), itr.next());
const si = 'ab'[Symbol.iterator](); log(si.next().value, [...si]);
const mi = new Map([[1, 2]])[Symbol.iterator](); log(mi.next(), mi.next().done);
try { for (const x of 5) ; } catch (e) { log(e.name + ': ' + e.message); }
try { [...{}]; } catch (e) { log(e.name); }
try { new Map([1]); } catch (e) { log(e.name); }
try { Map(); } catch (e) { log(e.name); }
const bad = { [Symbol.iterator]() { return { next() { return 5; } }; } };
try { [...bad]; } catch (e) { log(e.name); }
const counts = new Map(); for (const w of 'the quick the lazy the'.split(' ')) counts.set(w, (counts.get(w) || 0) + 1);
log([...counts].sort((x, y) => y[1] - x[1] || (x[0] < y[0] ? -1 : 1)).map(e => e.join(':')));
const sym1 = Symbol('one'), symObj = { [sym1]: 1, [Symbol.iterator]: 'not callable' }; log(symObj[sym1], typeof Symbol.iterator, Symbol.iterator.toString(), Object.keys(symObj).length);
const grouped = Object.fromEntries(new Map([['k1', 1], ['k2', 2]])); log(grouped, Object.entries(grouped).length, new Map(Object.entries(grouped)).get('k2'));
const inter = new Set([1, 2, 3]), other = new Set([2, 3, 4]); log([...inter].filter(x => other.has(x)), [...new Set([...inter, ...other])]);
const weakish = new Map(); const k1 = { id: 1 }, k2 = { id: 1 }; weakish.set(k1, 'first'); weakish.set(k2, 'second'); log(weakish.size, weakish.get(k1), weakish.get({ id: 1 }));
