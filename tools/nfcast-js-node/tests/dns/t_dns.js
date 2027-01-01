const dns = require('dns');
const out = (l, v) => console.log(l + ' ' + JSON.stringify(v));
dns.lookup('localhost', { family: 4 }, (e, addr, fam) => {
  out('v4', [e && e.code, addr, fam]);
  dns.lookup('localhost', { all: true, family: 4 }, (e2, list) => {
    out('all', [e2 && e2.code, (list || []).map((x) => x.address + '/' + x.family)]);
    dns.lookup('no-such-host.invalid', { family: 4 }, (e3, a3) => {
      out('missing', [e3 && e3.code, e3 && e3.syscall, e3 && e3.hostname, a3]);
      dns.promises.lookup('localhost', { family: 4 }).then((r) => {
        out('promise', r);
      });
    });
  });
});
