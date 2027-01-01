const url = require('url');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
const cases = ['https://user:pw@Example.COM:443/a/./b/../c?x=1&y=two#frag', 'http://example.com', 'http://example.com:8080/p q/r?s=a b', 'file:///home/u/my%20file.txt', 'mailto:someone@example.com', 'https://a.b/c/d/', 'HTTP://X.Y/%7Efoo'];
for (const c of cases) {
  const u = new URL(c);
  out('href', u.href);
  out('parts', [u.protocol, u.username, u.password, u.host, u.hostname, u.port, u.pathname, u.search, u.hash, u.origin]);
}
out('rel1', new URL('../x?q=1', 'https://h.com/a/b/c').href);
out('rel2', new URL('/root', 'https://h.com/a/b').href);
out('rel3', new URL('//other.org/p', 'https://h.com/a').href);
out('rel4', new URL('?k=v', 'https://h.com/a/b?old=1#h').href);
out('rel5', new URL('#top', 'https://h.com/a/b?q').href);
try { new URL('not a url'); } catch (e) { out('invalid', [e.name, e.code, e.message]); }
const sp = new URLSearchParams('a=1&b=two%20words&a=3&c=+plus');
out('sp', [sp.get('a'), sp.getAll('a'), sp.get('b'), sp.get('c'), sp.has('zz'), sp.toString()]);
sp.set('a', '9'); sp.append('d', 'x y&z'); sp.delete('b');
out('sp2', sp.toString());
out('spEntries', [...sp.entries()]);
const u2 = new URL('https://h.com/p?x=1');
u2.searchParams.append('y', '2');
out('linked', u2.href);
out('fileToPath', url.fileURLToPath('file:///tmp/a%20b/c.txt'));
out('pathToFile', url.pathToFileURL('/tmp/a b/c#d.txt').href);
out('resolve', [url.resolve('https://h.com/a/b', 'c'), url.resolve('https://h.com/a/b/', '../d'), url.resolve('http://x.y/', 'https://z/q')]);
const p = url.parse('http://user:pass@host.com:8080/p/a/t/h?query=string#hash');
out('parse', [p.protocol, p.auth, p.host, p.port, p.hostname, p.hash, p.search, p.query, p.pathname, p.path, p.href, p.slashes]);
out('parseQ', url.parse('/x/y?a=1&b=2', true).query);
out('parseNoProto', [url.parse('example.com/path?z=9').pathname, url.parse('example.com/path?z=9').search]);
out('format', url.format({ protocol: 'https', host: 'h.com', pathname: '/p', query: { a: 1, b: 'x y' } }));
out('formatHash', url.format({ protocol: 'http:', hostname: 'q.io', port: 81, pathname: 'z', hash: 'h' }));
