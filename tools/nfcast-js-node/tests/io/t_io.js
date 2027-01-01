const fs = require('fs');
const path = require('path');
const dir = '/tmp/claude-0/s/840781195981/scratchpad/spike/io/work';
const out = (l, v) => console.log(l + ' ' + JSON.stringify(v));
fs.rmSync ? 0 : 0;
try { fs.rmdirSync(dir + '/sub'); } catch (e) {}
try { fs.unlinkSync(dir + '/a.txt'); } catch (e) {}
try { fs.unlinkSync(dir + '/b.txt'); } catch (e) {}
fs.mkdirSync(dir, { recursive: true });
fs.writeFileSync(dir + '/a.txt', 'hello sync\n');
out('readSync', fs.readFileSync(dir + '/a.txt', 'utf8'));
out('existsSync', [fs.existsSync(dir + '/a.txt'), fs.existsSync(dir + '/nope')]);
const st = fs.statSync(dir + '/a.txt');
out('statSync', [st.size, st.isFile(), st.isDirectory()]);
try { fs.readFileSync(dir + '/missing.txt', 'utf8'); } catch (e) { out('enoent', [e.code, e.syscall, e.errno, e.message.replace(dir, '<dir>')]); }
let bytes = fs.readFileSync(dir + '/a.txt');
out('bytesLen', bytes.length);

fs.readFile(dir + '/a.txt', 'utf8', (err, text) => {
  out('readCb', [err, text]);
  fs.writeFile(dir + '/b.txt', 'async write ' + 'x'.repeat(200000), (err2) => {
    out('writeCb', err2);
    fs.stat(dir + '/b.txt', (e3, s3) => {
      out('statCb', [e3, s3.size]);
      fs.readdir(dir, (e4, names) => {
        out('readdirCb', [e4, names.slice().sort()]);
        fs.readFile(dir + '/none.txt', (e5, d5) => {
          out('missingCb', [e5.code, d5]);
          step2();
        });
      });
    });
  });
});

function step2() {
  setTimeout(() => out('timeout-short', 1), 1);
  const id = setTimeout(() => out('NEVER', 0), 5);
  clearTimeout(id);
  let n = 0;
  const iv = setInterval(() => { n++; out('interval', n); if (n === 3) { clearInterval(iv); fs.promises.readFile(dir + '/a.txt', 'utf8').then((t) => { out('promiseRead', t); return fs.promises.rename(dir + '/b.txt', dir + '/c.txt'); }).then(() => fs.promises.stat(dir + '/c.txt')).then((s) => { out('promiseRenamed', s.size); return fs.promises.readFile(dir + '/gone'); }).catch((e) => { out('promiseErr', e.code); step3(); }); } }, 2);
  setImmediate((v) => out('immediate', v), 'imm');
  process.stdout.write('stdout write without newline|');
  process.stdout.write('done\n');
}

function step3() {
  setTimeout((a, b) => out('timeout', [a, b]), 20, 'x', 7);
  fs.unlinkSync(dir + '/c.txt');
  out('afterUnlink', fs.existsSync(dir + '/c.txt'));
  fs.mkdirSync(dir + '/sub/deeper', { recursive: true });
  out('nestedDirs', fs.readdirSync(dir + '/sub'));
  fs.rmdirSync(dir + '/sub/deeper');
  fs.rmdirSync(dir + '/sub');
  out('end', 'ok');
}
console.log('sync part finished');
