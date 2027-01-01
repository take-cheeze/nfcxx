const cp = require('child_process');
for (let i = 0; i < 300; i++) { const m = cp.spawnSync('no-such-command-xyz'); try { cp.execSync('exit 4', { stdio: 'pipe' }); } catch (e) {} }
console.log('done');
