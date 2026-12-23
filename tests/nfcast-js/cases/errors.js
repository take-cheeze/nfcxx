// Errors: the built-in types, their messages, what the runtime throws.
const log = (...xs) => console.log(xs.map(String).join(' '));
const e = new Error('msg');
log(e.name, e.message, String(e), e instanceof Error, Object.keys(e).length, typeof e.stack, e.toString(), Object.prototype.toString.call(e), e.constructor === Error);
for (const T of [TypeError, RangeError, ReferenceError, SyntaxError, EvalError, URIError]) {
  const x = new T('m');
  log(x.name, String(x), x instanceof T, x instanceof Error, T.prototype.name, Object.getPrototypeOf(T) === Error, T.name, T('called').message);
}
log(String(new Error()), String(new Error('')), new Error(undefined).message === '', new Error(42).message, new Error('c', { cause: 'why' }).cause, Error('no new') instanceof Error);
const custom = new Error('m'); custom.name = 'Custom'; custom.extra = 1; log(String(custom), custom.extra, Object.keys(custom).join());
const attempt = f => { try { f(); return 'no error'; } catch (err) { return err.name + ': ' + err.message; } };
log(attempt(() => null.prop));
log(attempt(() => undefined.prop));
log(attempt(() => { const o = {}; o.a.b; }));
log(attempt(() => { null.prop = 1; }));
log(attempt(() => { undefined[0] = 1; }));
log(attempt(() => nope));
log(attempt(() => nope()));
log(attempt(() => { const o = {}; o.method(); }));
log(attempt(() => { const notFn = 5; notFn(); }));
log(attempt(() => { new (void 0)(); }).split(':')[0]);
log(attempt(() => { const obj = { a: 1 }; new obj.a(); }));
log(attempt(() => { new (() => {})(); }).split(':')[0]);
log(attempt(() => { const c = 1; c = 2; }));
log(attempt(() => { x; let x; }));
log(attempt(() => 1 in 5));
log(attempt(() => ({}) instanceof 5));
log(attempt(() => { [].length = -1; }));
log(attempt(() => 'x'.repeat(-1)));
log(attempt(() => (1).toFixed(101)));
log(attempt(() => (1).toString(1)));
log(attempt(() => Symbol() + ''));
log(attempt(() => +Symbol()));
log(attempt(() => { class A { constructor() { this.x; } } class B extends A { constructor() { this.y = 1; super(); } } new B(); }));
log(attempt(() => Object.defineProperty(1, 'x', {})));
log(attempt(() => Object.create(5)));
log(attempt(() => { const o = {}; o.__proto__ = o; const p = Object.create(o); Object.setPrototypeOf(o, p); }));
log(attempt(() => JSON.parse('{')).split(':')[0]);
log(attempt(() => { throw 5; }), attempt(() => { throw { name: 'N', message: 'M' }; }));
log(attempt(() => ({ valueOf() { return {}; }, toString() { return {}; } }) + 1));
log(attempt(() => new Function('return ]')()).split(':')[0], attempt(() => eval('var 1x')).split(':')[0], attempt(() => eval('(')).split(':')[0]);
function thrower() { throw new RangeError('deep'); }
function mid() { thrower(); }
try { mid(); } catch (err) { log(err.name, err.message, err.stack.includes('thrower'), err.stack.includes('mid')); }
const order = [];
try { try { throw new Error('first'); } finally { order.push('finally'); } } catch (err) { order.push(err.message); }
log(order.join());
const wrapped = (() => { try { JSON.parse('nope'); } catch (cause) { return new Error('wrapped', { cause }); } })();
log(wrapped.message, wrapped.cause.name, wrapped.cause instanceof SyntaxError);
log(typeof Error.prototype.toString, Error.prototype.toString.call({ name: 'N', message: 'M' }), Error.prototype.toString.call({}), Error.prototype.name, Error.prototype.message === '', RangeError.prototype instanceof Error);
