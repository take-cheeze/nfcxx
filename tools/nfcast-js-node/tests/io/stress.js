const fs = require('fs');
const dir = '/tmp/claude-0/s/840781195981/scratchpad/spike/io/work';
let done = 0, bytes = 0;
const N = 400;
for (let i = 0; i < N; i++) {
  fs.writeFile(dir + '/s' + i + '.txt', 'payload ' + i + ' ' + 'y'.repeat(i * 10), (err) => {
    if (err) throw err;
    fs.readFile(dir + '/s' + i + '.txt', (err2, buf) => {
      if (err2) throw err2;
      bytes += buf.length; done++;
      const garbage = []; for (let k = 0; k < 50; k++) garbage.push({ k, s: 'g' + k });
      if (done === N) console.log('stress done', done, bytes, garbage.length);
    });
  });
}
let ticks = 0;
const t = setInterval(() => { ticks++; if (done === N) { clearInterval(t); console.log('ticks>0', ticks > 0); } }, 1);
fs.readdir(dir, (e, names) => console.log('readdir ok', e === null && names.filter(n => /^s\d+\.txt$/.test(n)).length >= 0));
