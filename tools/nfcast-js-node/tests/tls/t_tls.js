const fs = require('fs');
const path = require('path');
const tls = require('tls');
const https = require('https');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
const work = path.join(__dirname, 'work');
const key = fs.readFileSync(path.join(work, 'key.pem'), 'utf8');
const cert = fs.readFileSync(path.join(work, 'cert.pem'), 'utf8');

const server = https.createServer({ key, cert }, (req, res) => {
  let body = '';
  req.setEncoding('utf8');
  req.on('data', (d) => { body += d; });
  req.on('end', () => {
    res.writeHead(200, { 'Content-Type': 'text/plain' });
    res.end(req.method + ' ' + req.url + ' host=' + req.headers.host.split(':')[0] + ' body=' + body);
  });
});

// the TLS echo: one server socket per connection, echoing what comes in until the peer ends
const echo = tls.createServer({ key, cert }, (sock) => {
  sock.on('data', (d) => sock.write('echo:' + d.toString()));
  sock.on('end', () => sock.end());
  sock.on('error', () => {});
});

function get(opts) {
  return new Promise((resolve) => {
    const req = https.request(opts, (res) => {
      let data = '';
      res.setEncoding('utf8');
      res.on('data', (d) => { data += d; });
      res.on('end', () => resolve({ status: res.statusCode, body: data }));
    });
    req.on('error', (e) => resolve({ error: e.code || e.message }));
    req.end(opts.body);
  });
}

function probe(port, opts) {
  return new Promise((resolve) => {
    const sock = tls.connect(Object.assign({ host: '127.0.0.1', port }, opts));
    sock.on('secureConnect', () => {
      const r = { authorized: sock.authorized, encrypted: sock.encrypted };
      sock.end();
      sock.on('close', () => resolve(r));
    });
    sock.on('error', (e) => resolve({ error: e.code }));
  });
}

server.listen(0, '127.0.0.1', async () => {
  const port = server.address().port;
  out('https get', await get({ host: '127.0.0.1', port, path: '/hello?x=1', ca: cert, headers: { 'User-Agent': 'tls-test' } }));
  out('https post', await get({ host: '127.0.0.1', port, path: '/p', method: 'POST', ca: cert, body: 'abcd', headers: { 'Content-Length': 4 } }));
  out('untrusted', await get({ host: '127.0.0.1', port, path: '/' }));
  out('untrustedAllowed', await get({ host: '127.0.0.1', port, path: '/', rejectUnauthorized: false }));
  server.close(() => out('https closed', true));

  echo.listen(0, '127.0.0.1', async () => {
    const p = echo.address().port;
    out('verified', await probe(p, { ca: cert, servername: 'localhost' }));
    out('selfSignedRejected', await probe(p, {}));
    out('hostMismatch', await probe(p, { ca: cert, servername: 'example.invalid' }));
    out('noVerify', await probe(p, { rejectUnauthorized: false }));

    const sock = tls.connect({ host: '127.0.0.1', port: p, ca: cert, servername: 'localhost' });
    let reply = '';
    sock.setEncoding('utf8');
    sock.on('data', (d) => { reply += d; });
    sock.on('close', () => { out('echo', reply); echo.close(() => out('echo closed', true)); });
    sock.write('written before the handshake ');
    sock.end('then ended');
  });
});
