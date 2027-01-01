const vm = require('vm');
const dns = require('dns');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
out('runInThisContext', vm.runInThisContext('1 + 2'));
out('Script', new vm.Script('[1,2].length').runInThisContext());
out('dnsConsts', [dns.ADDRCONFIG, dns.V4MAPPED, dns.ALL]);
dns.lookup('localhost', { family: 4 }, (e, addr, fam) => out('lookup', [e, addr, fam]));
