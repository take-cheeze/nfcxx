const cp = require('child_process');
const out = (l, v) => console.log(l + ' ' + (typeof v === 'string' ? v : JSON.stringify(v)));
// synchronous
out('execSync', cp.execSync('echo sync-hello').toString());
out('execSyncEnc', cp.execSync('printf abc', { encoding: 'utf8' }));
const r = cp.spawnSync('sh', ['-c', 'echo out; echo err >&2; exit 3']);
out('spawnSync', [r.status, r.signal, r.stdout.toString(), r.stderr.toString()]);
out('spawnSyncEnc', cp.spawnSync('sh', ['-c', 'printf x'], { encoding: 'utf8' }).stdout);
const miss = cp.spawnSync('no-such-command-xyz');
out('spawnSyncMissing', [miss.error && miss.error.code, miss.status]);
try { cp.execSync('exit 4', { stdio: 'pipe' }); } catch (e) { out('execSyncFail', [e.status, e.message.split('\n')[0]]); }
out('execFileSync', cp.execFileSync('sh', ['-c', 'echo $FOO'], { env: { FOO: 'bar', PATH: process.env.PATH } }).toString());
out('cwd', cp.execSync('pwd', { cwd: '/' }).toString());
out('stdinSync', cp.spawnSync('cat', { input: 'piped in' }).stdout.toString());
// asynchronous
cp.exec('echo async-hello', (err, stdout, stderr) => {
  out('exec', [err, stdout, stderr]);
  cp.exec('echo oops >&2; exit 2', (err2, so, se) => {
    out('execFail', [err2.code, err2.killed, err2.signal, so, se]);
    cp.execFile('sh', ['-c', 'echo file-arg', 'x'], (e3, so3) => {
      out('execFile', [e3, so3]);
      const c = cp.spawn('cat');
      let got = '';
      c.stdout.on('data', (d) => { got += d.toString(); });
      c.on('close', (code, sig) => {
        out('spawnCat', [code, sig, got]);
        const s = cp.spawn('sh', ['-c', 'exit 5']);
        s.on('exit', (code2, sig2) => out('spawnExit', [code2, sig2]));
        s.on('close', (code3) => {
          out('spawnClose', code3);
          const miss2 = cp.spawn('no-such-command-xyz', []);
          miss2.on('error', (e) => {
            out('spawnErr', [e.code, e.syscall, e.spawnargs]);
            const sl = cp.spawn('sleep', ['5']);
            sl.on('close', (code4, sig4) => out('killed', [code4, sig4]));
            sl.kill();
          });
        });
      });
      c.stdin.write('line one\n');
      c.stdin.end('line two\n');
    });
  });
});
