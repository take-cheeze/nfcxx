// async generators: see the file's own lines; the expected output is Node.js's (regen.sh).
async function* ag(n) { try { for (let i = 0; i < n; i++) { const v = yield await Promise.resolve(i * 2); if (v) console.log('sent', v); } return 'end'; } finally { console.log('agen fin'); } }
(async () => {
  const out = []; for await (const v of ag(3)) out.push(v); console.log(out.join());
  const it = ag(5); console.log(JSON.stringify([await it.next(), await it.next('x'), await it.return('r'), await it.next()]));
  for await (const v of [1, Promise.resolve(2), 3]) out.push(v); console.log(out.join());
  async function* del() { yield* ag(2); yield* [7, 8]; } const d = []; for await (const v of del()) d.push(v); console.log(d.join());
  const q = ag(2); const ps = [q.next(), q.next(), q.next(), q.next()]; console.log(JSON.stringify(await Promise.all(ps)));
  class C { async *m() { yield 1; yield 2; } static async *[Symbol.asyncIterator]() { yield 's'; } } const c = []; for await (const v of new C().m()) c.push(v); for await (const v of C) c.push(v); console.log(c.join());
  try { for await (const v of (async function* () { yield 1; throw new Error('agen err'); })()) console.log(v); } catch (e) { console.log(e.message); }
  outer: for await (const a of [1, 2]) { for await (const b of [10, 20]) { if (b === 20) continue outer; console.log(a + b); } }
  console.log(Object.prototype.toString.call(ag(1)), typeof ag(1)[Symbol.asyncIterator]);
})().catch(e => console.log('FAIL', e));
