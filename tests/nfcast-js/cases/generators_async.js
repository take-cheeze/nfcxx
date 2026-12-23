// generators async: see the file's own lines; the expected output is Node.js's (regen.sh).
function* g(a) { try { var x = yield a; var y = yield x * 2; return x + y; } finally { console.log('fin'); } }
var it = g(1); console.log(JSON.stringify([it.next(), it.next(10), it.next(5), it.next()]));
it = g(1); it.next(); console.log(JSON.stringify(it.return(7)), JSON.stringify(it.next()));
it = g(1); it.next(); try { it.throw(new Error('boom')); } catch (e) { console.log(e.message); }
function* inner() { var r = yield 1; console.log('got', r); yield 2; return 'ret'; }
function* outer() { var v = yield* inner(); yield v; yield* [10, 20]; }
console.log([...outer()].join(), Array.from(outer()).length);
var o = outer(); o.next(); console.log(JSON.stringify(o.next('sent')));
function* fib() { let [a, b] = [0, 1]; for (;;) { yield a; [a, b] = [b, a + b]; } }
var out = []; for (const v of fib()) { if (v > 50) break; out.push(v); } console.log(out.join());
class K { *[Symbol.iterator]() { yield 1; yield 2; } static *s() { yield 's'; } } console.log([...new K()].join(), [...K.s()].join());
var obj = { *gen() { yield* [1, 2, 3].map(x => x * 2); } }; console.log([...obj.gen()].join());
function* fin() { try { yield 1; yield 2; } finally { yield 'cleanup'; } }
var f = fin(); f.next(); console.log(JSON.stringify([f.return('r'), f.next(), f.next()]));
console.log(typeof g, g.constructor.name !== undefined, Object.prototype.toString.call(g(1)), g(1)[Symbol.iterator]() !== undefined);
async function af(x) { console.log('start', x); var v = await x; console.log('after', v); var w = await Promise.resolve(v + 1); return w * 2; }
af(1).then(v => console.log('resolved', v)); console.log('sync end');
(async () => { try { await Promise.reject(new Error('rej')); } catch (e) { console.log('caught', e.message); } finally { console.log('afin'); } throw new TypeError('tt'); })().catch(e => console.log(e.name));
Promise.all([1, Promise.resolve(2), new Promise(r => queueMicrotask(() => r(3)))]).then(v => console.log('all', v.join()));
Promise.race([new Promise(() => {}), Promise.resolve('fast')]).then(v => console.log(v));
Promise.allSettled([Promise.reject(1), 2]).then(v => console.log(JSON.stringify(v)));
Promise.any([Promise.reject(1), Promise.resolve(9)]).then(v => console.log('any', v));
new Promise((_, rej) => rej('x')).finally(() => console.log('finally')).catch(e => console.log('c', e));
class A { async m() { return await 5; } static async s() { return 's'; } } new A().m().then(v => console.log('m', v)); A.s().then(console.log);
const sleepy = async (n) => { for (let i = 0; i < n; i++) await null; return n; }; sleepy(3).then(v => console.log('sleepy', v));
