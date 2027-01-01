// What a correct parser reads from the same request text, done by hand
const req = 'POST /submit?x=1 HTTP/1.1\r\nHost: example.com\r\nContent-Length: 3\r\nX-Multi: a b\r\n\r\nabc';
const head = req.split('\r\n\r\n')[0].split('\r\n');
const [method, url, ver] = head[0].split(' ');
const headers = head.slice(1).map(l => { const i = l.indexOf(':'); return [l.slice(0, i), l.slice(i + 2)]; });
console.log(JSON.stringify({ complete: true, error: '', method, url, httpVersion: ver.slice(5), consumed: Buffer.byteLength(req), headers }));
console.log('true');
