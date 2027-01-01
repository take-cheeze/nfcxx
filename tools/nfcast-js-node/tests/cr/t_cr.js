const crypto = require('crypto');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
out('md5', crypto.createHash('md5').update('hello').digest('hex'));
out('sha1', crypto.createHash('sha1').update('hello').digest('hex'));
out('sha256', crypto.createHash('sha256').update('hel').update('lo').digest('hex'));
out('sha512b64', crypto.createHash('sha512').update('hello').digest('base64'));
out('sha256buf', crypto.createHash('sha256').update(Buffer.from('abc')).digest().length);
out('sha384', crypto.createHash('SHA384').update('').digest('hex'));
out('hmac', crypto.createHmac('sha256', 'key').update('The quick brown fox').digest('hex'));
out('hmacBuf', crypto.createHmac('sha1', Buffer.from('k')).update('x').digest('base64url'));
out('hashFn', crypto.hash('sha256', 'abc'));
const h = crypto.createHash('sha256').update('a'); const c = h.copy(); c.update('b');
out('copy', [h.digest('hex') === crypto.createHash('sha256').update('a').digest('hex'), c.digest('hex') === crypto.createHash('sha256').update('ab').digest('hex')]);
try { crypto.createHash('nope-hash'); } catch (e) { out('badAlgo', e.message); }
try { const d = crypto.createHash('md5'); d.digest(); d.digest(); } catch (e) { out('twice', e.message); }
out('rbLen', [crypto.randomBytes(16).length, crypto.randomBytes(0).length]);
out('uuid', /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(crypto.randomUUID()));
const ri = crypto.randomInt(5, 10); out('randomInt', ri >= 5 && ri < 10);
out('tse', [crypto.timingSafeEqual(Buffer.from('ab'), Buffer.from('ab')), crypto.timingSafeEqual(Buffer.from('ab'), Buffer.from('ac'))]);
out('hashes', crypto.getHashes().includes('sha256'));
out('globalUUID', typeof globalThis.crypto.randomUUID());
crypto.randomBytes(4, (e, b) => out('rbCb', [e, b.length]));
