import def, { x, inc, y as why } from './b.mjs';
import * as ns from './b.mjs';
export { x as ex } from './b.mjs';
export * from './c.mjs';
console.log(def, x, why, typeof inc, hoisted());
inc(); console.log(x, ns.x, Object.keys(ns).join(), ns[Symbol.toStringTag], typeof import.meta);
export function hoisted() { return 'h'; }
export default class Named {}
export const k = await Promise.resolve(7);
console.log(k, Named.name);
try { ns.x = 1; } catch (e) { console.log(e.name); }
const m = await import('./c.mjs');
console.log(m.c, m.default, Object.keys(m).join());
import('./tdz.mjs').catch(e => console.log('rejected', e.name)).then(() => import('./c.mjs')).then(again => console.log(again === m, Object.isFrozen(again), Reflect.ownKeys(again).length));
import defer * as lazy from './lazy.mjs';
import './await_using.mjs';
console.log('lazy', globalThis.lazyRan, Object.prototype.toString.call(lazy)); console.log(lazy.value, globalThis.lazyRan, lazy.then);
import.defer('./lazy.mjs').then(ns => console.log(ns === lazy, ns.value));
