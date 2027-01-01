const net = require('net');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
out('isIP', [net.isIP('127.0.0.1'), net.isIP('nope'), net.isIPv4('10.0.0.1'), net.isIPv6('::1')]);
const server = net.createServer((sock) => {
  let got = '';
  sock.setEncoding('utf8');
  sock.on('data', (d) => { got += d; });
  sock.on('end', () => { sock.end('echo:' + got); });
});
server.listen(0, '127.0.0.1', () => {
  const { port, address } = server.address();
  out('listening', [address, typeof port, port > 0]);
  const c = net.connect(port, '127.0.0.1', () => { c.write('hello '); c.end('world'); });
  let reply = '';
  c.setEncoding('utf8');
  c.on('data', (d) => { reply += d; });
  c.on('close', () => { out('reply', reply); server.close(() => out('closed', true)); });
});
