// Arrays: methods, holes, sorting, iterators, array-likes.
const log = (...xs) => console.log(xs.map(x => typeof x === 'object' && x !== null ? JSON.stringify(x) : String(x)).join(' '));
const a = [1, 2, 3];
log(a.push(4, 5), a.pop(), a.shift(), a.unshift(0), a, a.length, a[10], a.at(-1), a.at(9));
log(a.slice(1), a.slice(-2), a.slice(1, -1), a.slice(5), a.concat([9], 8, [[7]]), a.join('-'), a.join(), [null, undefined, 1].join(), [[1, 2], [3]].join(';'));
log(a.indexOf(3), a.indexOf(9), a.lastIndexOf(2), a.includes(2), [NaN].includes(NaN), [NaN].indexOf(NaN), a.indexOf(2, 2), a.reverse(), a);
const sp = [1, 2, 3, 4, 5];
log(sp.splice(1, 2), sp, sp.splice(1, 0, 'a', 'b'), sp, sp.splice(-1), sp, sp.splice(2), sp, sp.splice(), sp);
log([1, 2, 3].map(x => x * 2), [1, 2, 3, 4].filter(x => x % 2), [1, 2, 3].reduce((s, x) => s + x), [1, 2, 3].reduce((s, x) => s + x, 10), [[1], [2]].reduceRight((s, x) => s.concat(x), []));
log([1, 2, 3].some(x => x > 2), [1, 2, 3].every(x => x > 2), [1, 2, 3].find(x => x > 1), [1, 2, 3].findIndex(x => x > 5), [1, 2, 3].findLast(x => x < 3), [1, 2, 3].findLastIndex(x => x < 3));
const seen = []; [10, 20].forEach(function (v, i, arr) { seen.push(v + i + arr.length + this.k); }, { k: 100 }); log(seen);
log([3, 1, 2].sort(), [10, 9, 1, 100].sort(), [10, 9, 1, 100].sort((x, y) => x - y), ['b', undefined, 'a', , 'c'].sort(), [3, 1, 2].sort((x, y) => y - x), [].sort(), ['B', 'a', 'C'].sort());
const people = [{ n: 'b', a: 2 }, { n: 'a', a: 2 }, { n: 'c', a: 1 }, { n: 'd', a: 2 }];
log(people.sort((p, q) => p.a - q.a).map(p => p.n).join(''), [5, 1, 4].sort().reverse(), [1, [2, [3, [4]]]].flat(), [1, [2, [3, [4]]]].flat(Infinity), [1, 2].flatMap(x => [x, x * 10]));
log(new Array(3).length, new Array(3).join('x'), new Array(1, 2), Array(2).fill(0), Array.of(7), Array.from('abc'), Array.from({ length: 3 }, (_, i) => i * i), Array.from(new Set([1, 1, 2])), Array.from([1, 2], x => x + 1));
log(Array.isArray([]), Array.isArray({ length: 0 }), Array.isArray('a'), typeof [], [] instanceof Array, [1, 2, 3].fill(9, 1), [1, 2, 3].fill(0, -1));
const holes = [1, , 3];
log(holes.length, 1 in holes, holes[1], holes.map(x => x * 2), holes.filter(() => true), JSON.stringify(holes), Object.keys(holes), holes.indexOf(undefined), holes.includes(undefined));
let visited = 0; holes.forEach(() => visited++); log(visited, holes.reduce((s, x) => s + x), [, 'a'].findIndex(x => x === undefined));
const g = []; g[3] = 'x'; g.length = 5; log(g.length, JSON.stringify(g), g.join('|')); g.length = 1; log(g, g.length);
const big = []; big[99] = 1; log(big.length, big.filter(x => x).length, Object.keys(big).length);
const it = ['a', 'b'].entries(); log(it.next(), it.next(), it.next(), [...['a', 'b'].keys()], [...['a', 'b'].values()], typeof it[Symbol.iterator], it[Symbol.iterator]() === it);
const m = [[1, 2], [3, 4]]; m[1][0] = 'x'; log(m, m.length, m[0].length, m.map(r => r.join('')).join('/'), [].concat(...m));
const like = { 0: 'a', 1: 'b', length: 2 };
log(Array.prototype.map.call(like, x => x.toUpperCase()), Array.prototype.slice.call(like), Array.prototype.join ? Array.from(like).join('+') : '', Array.prototype.filter.call('abc', c => c !== 'b'));
function f() { return Array.prototype.slice.call(arguments).concat(Array.from(arguments).length, [...arguments].length); } log(f(1, 2));
const nums = [5, 3, 8, 1];
log(Math.max.apply(null, nums), nums.slice().sort((x, y) => x - y), nums, nums.toString(), String(nums), nums + '', [] + [], [1] * 2, [] == false);
const arr2 = [1, 2, 3]; arr2.extra = 'e'; arr2['5'] = 6; log(arr2.length, Object.keys(arr2), arr2.extra, arr2[5], arr2['2'], arr2[2.0], arr2['02']);
let total = 0; for (const [i, v] of [10, 20].entries()) total += i * v; log(total);
const stack = []; stack.push(1); stack.push(2); const queue = [1, 2, 3]; log(stack.pop(), stack, queue.shift(), queue, [].pop(), [].shift());
log([1, 2, 3].includes('2'), [1, 2, 3].indexOf('2'), ['1', '2'].map(Number), ['a', 'b'].map((x, i) => x + i), [0, 1, '', null, 'x'].filter(Boolean), [3, 2, 1].map(String).sort());
try { [].reduce((s, x) => s); } catch (e) { log(e.name + ': ' + e.message); }
try { [1].map(5); } catch (e) { log(e.name); }
try { new Array(-1); } catch (e) { log(e.name + ': ' + e.message); }
log(Array.from({ length: 5 }, (_, i) => i).filter(i => i % 2 === 0).map(i => i * i).reduce((s, x) => s + x, 0), [..."ab"].map((c, i, all) => all.length + c + i).join());
