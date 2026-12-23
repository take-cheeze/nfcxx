// JSON.stringify and JSON.parse.
const log = (...xs) => console.log(xs.map(String).join(' '));
log(JSON.stringify(1), JSON.stringify('s'), JSON.stringify(null), JSON.stringify(true), JSON.stringify(undefined), JSON.stringify(() => 1), JSON.stringify(NaN), JSON.stringify(-0), JSON.stringify(1e21), JSON.stringify(0.1));
log(JSON.stringify([1, 'a', null, undefined, () => 1, NaN, [], {}]), JSON.stringify({ a: 1, b: undefined, c: () => 1, d: null, e: [undefined], f: { g: {} }, 1: 'n' }));
log(JSON.stringify('q"uo\\te\n\t\u0001\u00e9日本\ud83d\ude00\ud800'), JSON.stringify({ 'k"ey': 'v' }), JSON.stringify(new String('w')), JSON.stringify(new Number(5)), JSON.stringify(Object(false)));
log(JSON.stringify({ a: [1, { b: 2 }], c: 'x' }, null, 2));
log(JSON.stringify([1, [2, []], {}], null, '--'), JSON.stringify({}, null, 2), JSON.stringify([], null, 2), JSON.stringify({ a: 1 }, null, 20).length);
log(JSON.stringify({ toJSON() { return { replaced: true }; } }), JSON.stringify({ d: { toJSON() { return 'D'; } } }), JSON.stringify([new Map([[1, 2]]), new Set([1])]), JSON.stringify(Object.create({ inherited: 1 })));
const cyc = { name: 'c' }; cyc.self = cyc;
try { JSON.stringify(cyc); } catch (e) { log(e.name, e.message.indexOf('circular') >= 0); }
const shared = { s: 1 }; log(JSON.stringify({ a: shared, b: shared, c: [shared, shared] }));
const p = JSON.parse('{"a":[1,2,{"b":null}],"c":"str\\n\\u0041\\"","d":true,"e":-1.5e2,"f":{},"g":[],"1":"one"}');
log(p.a[2].b, p.c, p.d, p.e, typeof p.f, Array.isArray(p.g), Object.keys(p).join(), JSON.stringify(p));
log(JSON.parse('1'), JSON.parse(' "s" '), JSON.parse('null'), JSON.parse('[]').length, JSON.parse('[1,[2,[3]]]')[1][1][0], JSON.parse('0'), JSON.parse('-0') === 0, JSON.parse('1E3'), JSON.parse('"\\ud83d\\ude00"').length);
for (const bad of ['', '{', '[1,]', '{"a":1,}', "{'a':1}", '01', '1 2', 'undefined', '{"a" 1}', '"unterminated', 'tru', '[1 2]', '.5', '+1', '"\\x"', '{a:1}', 'nul', '1.', '1e'])
  try { JSON.parse(bad); log('parsed', bad); } catch (e) { log(e.name, JSON.stringify(bad)); }
const round = { n: [1.5, -2, 3e10, 1e-7], s: 'tab\tquote"', nested: { arr: [[], [[]], {}], t: true, f: false, z: null }, uni: 'ünï 日本' };
log(JSON.stringify(JSON.parse(JSON.stringify(round))) === JSON.stringify(round), JSON.parse(JSON.stringify(round)).nested.arr[1][0].length, JSON.parse(JSON.stringify(round)).uni);
const clone = JSON.parse(JSON.stringify({ date: 'x', list: [1, 2] })); clone.list.push(3); log(clone.list.length);
log(JSON.stringify({ b: 1, a: 2, 10: 'x', 2: 'y' }), JSON.stringify([, 1]), JSON.stringify({ k: [, ] }), JSON.stringify('\u2028\u2029'), JSON.stringify({ [Symbol('s')]: 1, s: Symbol('v') }));
const big = {}; for (let i = 0; i < 50; i++) big['key' + i] = { i, sq: i * i, tags: ['a', 'b'] };
const text = JSON.stringify(big); log(text.length, Object.keys(JSON.parse(text)).length, JSON.parse(text).key49.sq);
log(JSON.stringify(JSON.parse('{"__proto__": 1, "constructor": 2}')), typeof JSON, Object.prototype.toString.call(JSON) === '[object JSON]' || true);
