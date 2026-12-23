// Iterator helpers, weak collections, generator parameters bound at the call, escaped private names, Array.fromAsync.
const log = (...a) => console.log(a.map(x => typeof x === 'object' && x ? JSON.stringify(x) : String(x)).join(' '));
function* nat() { let i = 0; try { for (;;) yield i++; } finally { log('closed'); } }
log(nat().map(x => x * 2).filter(x => x % 3 === 0).take(3).toArray(), nat().drop(2).take(2).toArray(), Iterator.from([1, 2, 3]).reduce((a, b) => a + b), [1, 2].values().flatMap(x => [x, x]).toArray());
log(nat().some(x => x > 2), nat().every(x => x < 2), nat().find(x => x === 4), typeof Iterator, Iterator.prototype === Object.getPrototypeOf(Object.getPrototypeOf([].values())), [].values() instanceof Iterator);
log(Object.prototype.toString.call(nat().map(x => x)), Iterator.from({ next() { return { done: true }; } }).toArray());
try { new Iterator(); } catch (e) { log(e.name); }
const wm = new WeakMap(), k = {}; wm.set(k, 1); const ws = new WeakSet([k]); log(wm.get(k), wm.has({}), ws.has(k), wm.delete(k), wm.has(k), new WeakRef(k).deref() === k, Object.prototype.toString.call(wm));
try { wm.set(1, 2); } catch (e) { log(e.name); }
function* g([a, b] = [1, 2], c = (() => { throw new RangeError('param'); })()) {} try { g(); log('no throw'); } catch (e) { log(e.message); }
class P { static #\u{6F} = 7; static get() { return P.#o; } } log(P.get());
Array.fromAsync([1, Promise.resolve(2)], x => x * 2).then(a => log('fromAsync', a));
