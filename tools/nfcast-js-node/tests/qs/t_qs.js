const qs = require('querystring');
const out = (l, v) => console.log(l + ' ' + JSON.stringify(v));
out('parse', qs.parse('a=1&b=two%20words&a=3&c&d=+plus+'));
out('parseSep', qs.parse('x:1;y:2', ';', ':'));
out('parseEmpty', qs.parse(''));
out('stringify', qs.stringify({ name: 'a b!', list: [1, 'x'], n: 2.5, t: true, u: null, f: undefined }));
out('stringifySep', qs.stringify({ a: 1, b: 2 }, ';', ':'));
out('escape', [qs.escape("a b/c?d=e&f!'()*"), qs.unescape('%41%20%zz')]);
out('roundtrip', qs.parse(qs.stringify({ k: 'v w', k2: ['1', '2'] })));
