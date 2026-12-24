// Leaving a finally block by a jump, targets before values, class element order, and the shortcuts of sorting, indexing
// and number text, each with what breaks it.
function show(...a) { console.log(a.map((x) => (typeof x === 'string' ? x : JSON.stringify(x))).join(' ')); }
function outcome(f) { try { return String(f()); } catch (e) { return e.name; } }

// a jump out of finally drops the pending return value
show(outcome(() => { for (const x of [1, 2, 3]) { try { return x; } finally { if (x < 3) continue; } } }));
show(outcome(() => { l: { try { return 'dropped'; } finally { break l; } } return 'after'; }));
show(outcome(() => { for (let i = 0; i < 3; i++) { try { throw new Error('gone'); } finally { continue; } } return 'done'; }));

// destructuring evaluates the target before it reads the value
{
  const log = [], o = { get p() { log.push('read'); return 1; } }, target = () => { log.push('target'); return {}; };
  ({ p: target().x } = o);
  [target().y] = { [Symbol.iterator]() { log.push('iterator'); return { next() { log.push('next'); return { done: true }; } }; } };
  show(log);
}

// class elements: names in order first, then the static fields and blocks in order
{
  const log = [], k = (n) => { log.push('name ' + n); return n; };
  class C { static [k('a')] = log.push('init a'); [k('b')]() {} static { log.push('block ' + typeof C); } static [k('c')] = log.push('init c'); }
  show(log);
}
show(outcome(() => { const o = { a: { b: 1 } }; return [delete o?.a?.b, delete o?.z?.b, JSON.stringify(o)]; }));

// sorting: the subtracting comparators, and what must not take their way
show([3, 1, 2, -1, 10, 1 / 3].sort((a, b) => a - b), [3, 1, 2].sort(function (x, y) { return y - x; }));
show([3, , 1, undefined, 2].sort((a, b) => a - b).length, ['10', '9', '1'].sort((a, b) => a - b), [3, NaN, 1].sort((a, b) => a - b).length);
show([10, 9, 1, '5', undefined].sort().join(), ['b', 'a', 'ab', ''].sort(), [true, 'false', null].sort().join());
show([{ v: 2, i: 0 }, { v: 1, i: 1 }, { v: 2, i: 2 }].sort((a, b) => a.v - b.v).map((x) => x.i));
show([1, 2, 3].sort((a, b) => 0), [2, 1].sort((a, b, c) => a - b), [{ valueOf() { return 2; } }, 1].sort((a, b) => a - b).length);

// walking and indexing: holes, inherited elements, what changes on the way
{
  const a = [1, , 3], seen = [];
  a.forEach((x, i) => { seen.push(i, x); if (i === 0) a.push(4); });
  show(seen);
  const pick = (o, i) => o[i];
  show([pick(a, 0), pick(a, 1) === undefined, pick(a, -1) === undefined, pick(a, 0.5) === undefined, pick('xyz', 1), pick({ 1: 'o' }, 1), pick(new Uint8Array([7]), 0)]);
  show(outcome(() => pick(null, 1)), outcome(() => { let r = y; let y = [1]; return r; }));
}

// number text: the shortest digits that read back
show([0.1 + 0.2, 1 / 3, 5e-324, 1.7976931348623157e308, 1e21, 123456789.125, 1e-7, 0.000001, -2.5, 4.35, 100.5e20, 1e100].map(String));
show([0, -0, 4294967295, 4294967296, -7, 1.5, null, undefined, [1, [2]]].join('|'));

// templates join in one go, in the order of the parts
{
  const log = [], v = (s) => ({ toString() { log.push(s); return s; } });
  show(`${v('a')}-${v('b')}${v('c')}`, log, `${1}${2}`, ``, `${''}`, `a${1}b${2}c${3}d${4}e${5}f${6}g${7}h${8}i${9}j`);
  show(outcome(() => `${Symbol('s')}`));
}

// apply: an arguments object, an array with holes, an array-like
{
  function count() { return [arguments.length, ...arguments].map(String).join(); }
  function pass() { return count.apply(this, arguments); }
  show(pass(), pass(1, 2, 3), count.apply(null, [1, , 3]), count.apply(null, { length: 2, 0: 'x' }), outcome(() => count.apply(null, 1)));
}
