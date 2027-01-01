const zlib = require('zlib');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
const msg = 'hello hello hello hello world '.repeat(40);
const gz = zlib.gzipSync(msg);
out('gzipMagic', [gz[0], gz[1]]);
out('gunzipRoundtrip', zlib.gunzipSync(gz).toString() === msg);
const df = zlib.deflateSync(msg);
out('deflateZlibHeader', [df[0], df[1]]);
out('inflateRoundtrip', zlib.inflateSync(df).toString() === msg);
out('rawRoundtrip', zlib.inflateRawSync(zlib.deflateRawSync(Buffer.from('abc'))).toString());
out('levels', [zlib.gunzipSync(zlib.gzipSync(msg, { level: 9 })).length, zlib.gunzipSync(zlib.gzipSync(msg, { level: 1 })).length]);
// decode the bytes Node produced: same inflater, different compressor build
const fromNode = Buffer.from(require('fs').readFileSync('node_gz.bin'));
out('decodeNodeOutput', zlib.gunzipSync(fromNode).toString() === msg);
try { zlib.gunzipSync(Buffer.from('not gzip data')); } catch (e) { out('badInputErr', 'thrown'); }
zlib.deflate('cb test', (e, r) => out('asyncDeflate', [e, zlib.inflateSync(r).toString()]));
