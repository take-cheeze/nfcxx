const path = require('path');
const EventEmitter = require('events');
const out = (l, v) => console.log(l + ' ' + JSON.stringify(v));
out('path', [path.join('/a/b', '../c', 'd.js'), path.resolve('x/y', '../z'), path.parse('/home/u/file.tar.gz')]);
const e = new EventEmitter(); const got = [];
e.on('data', (v) => got.push('a' + v)); e.prependListener('data', (v) => got.push('p' + v));
e.once('data', (v) => got.push('o' + v));
e.emit('data', 1); e.emit('data', 2);
out('events', [got, e.listenerCount('data')]);
try { e.emit('error', new Error('boom')); } catch (err) { out('error-event', err.message); }
const dual = require('dual'); const cj = require('cjsdep');
out('require-cond', [dual.kind, cj.beta()]);
const esmNs = require('./lib/util.mjs');
out('require-esm', [esmNs.answer, esmNs.greet('y')]);
