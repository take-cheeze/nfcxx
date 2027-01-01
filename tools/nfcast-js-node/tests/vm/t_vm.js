const vm = require('vm');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
out('newContext', vm.runInNewContext('x + y', { x: 1, y: 2 }));
const sb = { count: 1 };
vm.createContext(sb);
out('isContext', [vm.isContext(sb), vm.isContext({})]);
vm.runInContext('var added = count * 10; count = count + 1;', sb);
out('sandbox', { count: sb.count, added: sb.added });
const ctx = { n: 0 };
vm.createContext(ctx);
vm.runInContext('function bump() { return ++n; }', ctx);
out('persist', [vm.runInContext('bump(); bump();', ctx), ctx.n]);
out('typeofRequire', vm.runInNewContext('typeof require + " " + typeof console + " " + typeof Array'));
out('thisInThis', vm.runInThisContext('typeof globalThis.process'));
const arr = vm.runInNewContext('[1, 2, 3]');
out('arrayOtherRealm', [Array.isArray(arr), arr instanceof Array, arr.length]);
try { vm.runInNewContext('throw new RangeError("boom")'); } catch (e) { out('thrown', [e.name, e.message, e instanceof RangeError]); }
try { vm.runInNewContext('1 +'); } catch (e) { out('syntax', e.name); }
const s = new vm.Script('a * 2');
out('script', [s.runInNewContext({ a: 21 }), s.runInNewContext({ a: 5 })]);
const f = vm.compileFunction('return p + q', ['p', 'q']);
out('compileFunction', f(3, 4));
