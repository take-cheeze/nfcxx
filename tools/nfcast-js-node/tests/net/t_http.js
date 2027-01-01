const http = require('http');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
out('status', [http.STATUS_CODES[404], http.STATUS_CODES[200], http.METHODS.includes('PATCH')]);
const server = http.createServer((req, res) => {
  let body = '';
  req.setEncoding('utf8');
  req.on('data', (d) => { body += d; });
  req.on('end', () => {
    if (req.url === '/json') {
      res.writeHead(201, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ method: req.method, got: body, ua: req.headers['user-agent'] }));
    } else if (req.url === '/chunked') {
      res.setHeader('Content-Type', 'text/plain');
      res.write('part one, ');
      res.write('part two');
      res.end();
    } else if (req.url === '/missing') {
      res.statusCode = 404;
      res.end('nope');
    } else {
      res.end('hello ' + req.method + ' ' + req.url);
    }
  });
});
server.listen(0, '127.0.0.1', async () => {
  const port = server.address().port;
  const call = (opts, body) => new Promise((resolve, reject) => {
    const req = http.request({ host: '127.0.0.1', port, ...opts }, (res) => {
      let data = '';
      res.setEncoding('utf8');
      res.on('data', (d) => { data += d; });
      res.on('end', () => resolve({ status: res.statusCode, message: res.statusMessage, type: res.headers['content-type'], body: data }));
    });
    req.on('error', reject);
    if (body) req.write(body);
    req.end();
  });
  out('get', await call({ path: '/hello', method: 'GET' }));
  out('post', await call({ path: '/json', method: 'POST', headers: { 'User-Agent': 'nfc-test', 'Content-Type': 'text/plain' } }, 'payload!'));
  out('chunked', await call({ path: '/chunked' }));
  out('missing', await call({ path: '/missing' }));
  const r = await new Promise((res) => http.get(`http://127.0.0.1:${port}/url?x=1`, (resp) => { let d = ''; resp.on('data', (c) => { d += c; }); resp.on('end', () => res(d)); }));
  out('httpGetUrl', r);
  server.close(() => out('closed', true));
});
